// pad.cpp - Native Windows HID (DualSense / DualSense Edge / DualShock 4 USB & BT)
//         + Windows.Gaming.Input (Xbox BLE/BT/USB) + XInput + Xbox HID + WinMM fallback.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.gaming.input.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <setupapi.h>
#include <xinput.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "pad.h"
#include "player.h"

namespace {

constexpr USHORT kSonyVid = 0x054C;
constexpr USHORT kMicrosoftVid = 0x045E;
constexpr USHORT kPidDualShock4V1 = 0x05C4;
constexpr USHORT kPidDualShock4V2 = 0x09CC;
constexpr USHORT kPidDualShock4Adapter = 0x0BA0;
constexpr USHORT kPidDualSense = 0x0CE6;
constexpr USHORT kPidDualSenseEdge = 0x0DF2;

typedef DWORD(WINAPI *PFN_XInputGetStateEx)(DWORD, XINPUT_STATE *);

bool IsVirtualJoystick(WORD vid, WORD pid, const wchar_t *name)
{
	if (vid == 0x1234 && pid == 0xBEAD) return true;
	if (!name || !*name) return false;
	std::wstring lower;
	for (const wchar_t *p = name; *p; ++p)
		lower.push_back(static_cast<wchar_t>(std::towlower(*p)));
	return lower.find(L"vjoy") != std::wstring::npos;
}

long long NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int16_t AxisFromByte(uint8_t v)
{
	if (v == 0) return -32767;
	if (v == 255) return 32767;
	return static_cast<int16_t>((static_cast<int>(v) - 128) * 256);
}

int16_t ReadLe16(const uint8_t *p)
{
	return static_cast<int16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

float ScaleGyro(int16_t raw)
{
	return std::clamp(static_cast<float>(raw) * 0.0010652644f, -30.0f, 30.0f);
}

float ScaleAccel(int16_t raw)
{
	return std::clamp(static_cast<float>(raw) / 8192.0f, -5.0f, 5.0f);
}

uint32_t Crc32Step(uint32_t crc, const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; ++i)
	{
		crc ^= data[i];
		for (int b = 0; b < 8; ++b)
			crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
	}
	return crc;
}

uint32_t SonyBtCrc32(const uint8_t *report_without_crc, size_t len)
{
	const uint8_t seed = 0xA2;
	uint32_t crc = Crc32Step(0xFFFFFFFFu, &seed, 1);
	crc = Crc32Step(crc, report_without_crc, len);
	return ~crc;
}

void ApplyDpadHat(uint8_t hat, ChiakiControllerState &s)
{
	switch (hat & 0x0F)
	{
	case 0: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP; break;
	case 1: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT; break;
	case 2: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT; break;
	case 3: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT; break;
	case 4: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN; break;
	case 5: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT; break;
	case 6: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT; break;
	case 7: s.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT; break;
	default: break;
	}
}

void ApplySonyButtons(uint8_t b0, uint8_t b1, uint8_t b2, ChiakiControllerState &s)
{
	ApplyDpadHat(b0 & 0x0F, s);
	if (b0 & 0x10) s.buttons |= CHIAKI_CONTROLLER_BUTTON_BOX;
	if (b0 & 0x20) s.buttons |= CHIAKI_CONTROLLER_BUTTON_CROSS;
	if (b0 & 0x40) s.buttons |= CHIAKI_CONTROLLER_BUTTON_MOON;
	if (b0 & 0x80) s.buttons |= CHIAKI_CONTROLLER_BUTTON_PYRAMID;

	if (b1 & 0x01) s.buttons |= CHIAKI_CONTROLLER_BUTTON_L1;
	if (b1 & 0x02) s.buttons |= CHIAKI_CONTROLLER_BUTTON_R1;
	if ((b1 & 0x04) && s.l2_state == 0) s.l2_state = 255;
	if ((b1 & 0x08) && s.r2_state == 0) s.r2_state = 255;
	if (b1 & 0x10) s.buttons |= CHIAKI_CONTROLLER_BUTTON_SHARE;
	if (b1 & 0x20) s.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
	if (b1 & 0x40) s.buttons |= CHIAKI_CONTROLLER_BUTTON_L3;
	if (b1 & 0x80) s.buttons |= CHIAKI_CONTROLLER_BUTTON_R3;

	if (b2 & 0x01) s.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
	if (b2 & 0x02) s.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
}

struct TouchTracker
{
	ChiakiControllerState state{};
	int8_t slot_id[CHIAKI_CONTROLLER_TOUCHES_MAX] = { -1, -1 };

	TouchTracker() { Reset(); }

	void Reset()
	{
		chiaki_controller_state_set_idle(&state);
		slot_id[0] = -1;
		slot_id[1] = -1;
	}

	void Update(const uint8_t *tp, ChiakiControllerState &out)
	{
		for (int f = 0; f < CHIAKI_CONTROLLER_TOUCHES_MAX; ++f)
		{
			const uint8_t *p = tp + f * 4;
			const bool active = (p[0] & 0x80) == 0;
			if (active)
			{
				const uint16_t x = static_cast<uint16_t>(p[1] | ((p[2] & 0x0F) << 8));
				const uint16_t y = static_cast<uint16_t>(((p[2] >> 4) & 0x0F) | (p[3] << 4));
				if (slot_id[f] < 0)
					slot_id[f] = chiaki_controller_state_start_touch(&state, x, y);
				else
					chiaki_controller_state_set_touch_pos(&state, static_cast<uint8_t>(slot_id[f]), x, y);
			}
			else if (slot_id[f] >= 0)
			{
				chiaki_controller_state_stop_touch(&state, static_cast<uint8_t>(slot_id[f]));
				slot_id[f] = -1;
			}
		}
		out.touch_id_next = state.touch_id_next;
		memcpy(out.touches, state.touches, sizeof(state.touches));
	}
};

void ApplySonyImu(const uint8_t *gyro_p, const uint8_t *accel_p, ChiakiControllerState &out)
{
	out.gyro_x = ScaleGyro(ReadLe16(gyro_p + 0));
	out.gyro_y = ScaleGyro(ReadLe16(gyro_p + 2));
	out.gyro_z = ScaleGyro(ReadLe16(gyro_p + 4));
	out.accel_x = ScaleAccel(ReadLe16(accel_p + 0));
	out.accel_y = ScaleAccel(ReadLe16(accel_p + 2));
	out.accel_z = ScaleAccel(ReadLe16(accel_p + 4));
	out.orient_x = 0.0f;
	out.orient_y = 0.0f;
	out.orient_z = 0.0f;
	out.orient_w = 1.0f;
}

bool ParseDualSenseReport(const uint8_t *buf, size_t len, TouchTracker &touch, ChiakiControllerState &out)
{
	if (!buf || len < 10) return false;
	chiaki_controller_state_set_idle(&out);

	if (buf[0] == 0x01 && len >= 64)
	{
		// DualSense USB
		out.left_x = AxisFromByte(buf[1]);
		out.left_y = AxisFromByte(buf[2]);
		out.right_x = AxisFromByte(buf[3]);
		out.right_y = AxisFromByte(buf[4]);
		out.l2_state = buf[5];
		out.r2_state = buf[6];
		ApplySonyButtons(buf[8], buf[9], buf[10], out);
		ApplySonyImu(buf + 16, buf + 22, out);
		touch.Update(buf + 33, out);
		return true;
	}
	if (buf[0] == 0x31 && len >= 78)
	{
		// DualSense Bluetooth enhanced report (all offsets +1 vs USB payload after 0x31 header + seq)
		out.left_x = AxisFromByte(buf[2]);
		out.left_y = AxisFromByte(buf[3]);
		out.right_x = AxisFromByte(buf[4]);
		out.right_y = AxisFromByte(buf[5]);
		out.l2_state = buf[6];
		out.r2_state = buf[7];
		ApplySonyButtons(buf[9], buf[10], buf[11], out);
		ApplySonyImu(buf + 17, buf + 23, out);
		touch.Update(buf + 34, out);
		return true;
	}
	if (buf[0] == 0x01 && len < 64)
	{
		// DualSense Bluetooth basic report (before enhanced feature report 0x05)
		out.left_x = AxisFromByte(buf[1]);
		out.left_y = AxisFromByte(buf[2]);
		out.right_x = AxisFromByte(buf[3]);
		out.right_y = AxisFromByte(buf[4]);
		out.l2_state = buf[8];
		out.r2_state = buf[9];
		ApplySonyButtons(buf[5], buf[6], buf[7], out);
		return true;
	}
	return false;
}

bool ParseDualShock4Report(const uint8_t *buf, size_t len, TouchTracker &touch, ChiakiControllerState &out)
{
	if (!buf || len < 10) return false;
	chiaki_controller_state_set_idle(&out);

	if (buf[0] == 0x01 && len >= 64)
	{
		// DualShock 4 USB (also used by PS4 USB wireless adapter)
		out.left_x = AxisFromByte(buf[1]);
		out.left_y = AxisFromByte(buf[2]);
		out.right_x = AxisFromByte(buf[3]);
		out.right_y = AxisFromByte(buf[4]);
		out.l2_state = buf[8];
		out.r2_state = buf[9];
		ApplySonyButtons(buf[5], buf[6], buf[7], out);
		ApplySonyImu(buf + 13, buf + 19, out);
		touch.Update(buf + 35, out);
		return true;
	}
	if (buf[0] == 0x11 && len >= 78)
	{
		// DualShock 4 Bluetooth enhanced report (all offsets +2 vs USB)
		out.left_x = AxisFromByte(buf[3]);
		out.left_y = AxisFromByte(buf[4]);
		out.right_x = AxisFromByte(buf[5]);
		out.right_y = AxisFromByte(buf[6]);
		out.l2_state = buf[10];
		out.r2_state = buf[11];
		ApplySonyButtons(buf[7], buf[8], buf[9], out);
		ApplySonyImu(buf + 15, buf + 21, out);
		touch.Update(buf + 37, out);
		return true;
	}
	if (buf[0] == 0x01 && len < 64)
	{
		// DualShock 4 Bluetooth basic report
		out.left_x = AxisFromByte(buf[1]);
		out.left_y = AxisFromByte(buf[2]);
		out.right_x = AxisFromByte(buf[3]);
		out.right_y = AxisFromByte(buf[4]);
		out.l2_state = buf[8];
		out.r2_state = buf[9];
		ApplySonyButtons(buf[5], buf[6], buf[7], out);
		return true;
	}
	return false;
}

size_t BuildDualSenseOutputReport(bool bluetooth, const PadOutputState &st, uint8_t *out, size_t cap)
{
	if (!out) return 0;
	if (bluetooth)
	{
		if (cap < 78) return 0;
		memset(out, 0, 78);
		out[0] = 0x31;
		out[1] = 0x02;
		uint8_t *payload = out + 2;
		payload[0] = 0x03 | (st.has_triggers ? 0x0C : 0x00);
		payload[1] = st.has_led ? 0x04 : 0x00;
		payload[2] = st.rumble_right;
		payload[3] = st.rumble_left;
		if (st.has_triggers)
		{
			payload[10] = st.trig_right_type;
			memcpy(payload + 11, st.trig_right, 10);
			payload[21] = st.trig_left_type;
			memcpy(payload + 22, st.trig_left, 10);
		}
		if (st.has_led)
		{
			payload[44] = st.led_r;
			payload[45] = st.led_g;
			payload[46] = st.led_b;
		}
		const uint32_t crc = SonyBtCrc32(out, 74);
		out[74] = static_cast<uint8_t>(crc & 0xFF);
		out[75] = static_cast<uint8_t>((crc >> 8) & 0xFF);
		out[76] = static_cast<uint8_t>((crc >> 16) & 0xFF);
		out[77] = static_cast<uint8_t>((crc >> 24) & 0xFF);
		return 78;
	}
	else
	{
		if (cap < 48) return 0;
		memset(out, 0, 48);
		out[0] = 0x02;
		uint8_t *payload = out + 1;
		payload[0] = 0x03 | (st.has_triggers ? 0x0C : 0x00);
		payload[1] = st.has_led ? 0x04 : 0x00;
		payload[2] = st.rumble_right;
		payload[3] = st.rumble_left;
		if (st.has_triggers)
		{
			payload[10] = st.trig_right_type;
			memcpy(payload + 11, st.trig_right, 10);
			payload[21] = st.trig_left_type;
			memcpy(payload + 22, st.trig_left, 10);
		}
		if (st.has_led)
		{
			payload[44] = st.led_r;
			payload[45] = st.led_g;
			payload[46] = st.led_b;
		}
		return 48;
	}
}

size_t BuildDualShock4OutputReport(bool bluetooth, const PadOutputState &st, uint8_t *out, size_t cap)
{
	if (!out) return 0;
	if (bluetooth)
	{
		if (cap < 78) return 0;
		memset(out, 0, 78);
		out[0] = 0x11;
		out[1] = 0xC0;
		out[3] = 0x07;
		out[6] = st.rumble_right;
		out[7] = st.rumble_left;
		out[8] = st.has_led ? st.led_r : 0;
		out[9] = st.has_led ? st.led_g : 0;
		out[10] = st.has_led ? st.led_b : 32;
		const uint32_t crc = SonyBtCrc32(out, 74);
		out[74] = static_cast<uint8_t>(crc & 0xFF);
		out[75] = static_cast<uint8_t>((crc >> 8) & 0xFF);
		out[76] = static_cast<uint8_t>((crc >> 16) & 0xFF);
		out[77] = static_cast<uint8_t>((crc >> 24) & 0xFF);
		return 78;
	}
	else
	{
		if (cap < 32) return 0;
		memset(out, 0, 32);
		out[0] = 0x05;
		out[1] = 0xFF;
		out[4] = st.rumble_right;
		out[5] = st.rumble_left;
		out[6] = st.has_led ? st.led_r : 0;
		out[7] = st.has_led ? st.led_g : 0;
		out[8] = st.has_led ? st.led_b : 32;
		return 32;
	}
}

bool IsMatchPid(USHORT pid, PadKind &kind_out)
{
	if (pid == kPidDualSense || pid == kPidDualSenseEdge)
	{
		kind_out = PadKind::DualSense;
		return true;
	}
	if (pid == kPidDualShock4V1 || pid == kPidDualShock4V2 || pid == kPidDualShock4Adapter)
	{
		kind_out = PadKind::DualShock4;
		return true;
	}
	kind_out = PadKind::None;
	return false;
}

bool HasSignificantInput(const ChiakiControllerState &s)
{
	if (s.buttons != 0 || s.l2_state > 16 || s.r2_state > 16) return true;
	const int deadzone = 5000;
	return std::abs(s.left_x) > deadzone || std::abs(s.left_y) > deadzone ||
		   std::abs(s.right_x) > deadzone || std::abs(s.right_y) > deadzone;
}

bool StateChangedSignificantly(const ChiakiControllerState &a, const ChiakiControllerState &b)
{
	if (a.buttons != b.buttons) return true;
	if (std::abs(static_cast<int>(a.l2_state) - static_cast<int>(b.l2_state)) >= 24) return true;
	if (std::abs(static_cast<int>(a.r2_state) - static_cast<int>(b.r2_state)) >= 24) return true;
	const int kAxisDelta = 4000;
	if (std::abs(static_cast<int>(a.left_x) - static_cast<int>(b.left_x)) >= kAxisDelta) return true;
	if (std::abs(static_cast<int>(a.left_y) - static_cast<int>(b.left_y)) >= kAxisDelta) return true;
	if (std::abs(static_cast<int>(a.right_x) - static_cast<int>(b.right_x)) >= kAxisDelta) return true;
	if (std::abs(static_cast<int>(a.right_y) - static_cast<int>(b.right_y)) >= kAxisDelta) return true;
	return false;
}

struct SonyCandidate
{
	std::wstring path;
	PadKind kind = PadKind::None;
	bool bt = false;
	USHORT in_len = 0;
	USHORT out_len = 0;
};

int ScoreSonyCandidate(const SonyCandidate &c, bool prefer_dualsense)
{
	const int kind_score = (c.kind == PadKind::DualSense) ? (prefer_dualsense ? 4 : 2) : (prefer_dualsense ? 1 : 2);
	const int bus_score = c.bt ? 0 : 2;
	return kind_score + bus_score;
}

std::vector<SonyCandidate> EnumSonyCandidates()
{
	std::vector<SonyCandidate> found;
	GUID hid_guid = {};
	HidD_GetHidGuid(&hid_guid);
	HDEVINFO devs = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (devs == INVALID_HANDLE_VALUE) return found;

	SP_DEVICE_INTERFACE_DATA did = {};
	did.cbSize = sizeof(did);
	for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, nullptr, &hid_guid, idx, &did); ++idx)
	{
		DWORD needed = 0;
		SetupDiGetDeviceInterfaceDetailW(devs, &did, nullptr, 0, &needed, nullptr);
		if (needed == 0) continue;
		std::vector<uint8_t> detail_buf(needed);
		auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(detail_buf.data());
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, detail, needed, nullptr, nullptr)) continue;

		// Metadata-only probe (desiredAccess = 0) so exclusive readers do not hide the device.
		HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (h == INVALID_HANDLE_VALUE) continue;

		HIDD_ATTRIBUTES attr = {};
		attr.Size = sizeof(attr);
		PadKind pk = PadKind::None;
		if (HidD_GetAttributes(h, &attr) && attr.VendorID == kSonyVid && IsMatchPid(attr.ProductID, pk))
		{
			PHIDP_PREPARSED_DATA pp = nullptr;
			HIDP_CAPS caps = {};
			if (HidD_GetPreparsedData(h, &pp))
			{
				if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS &&
					caps.UsagePage == 0x01 && (caps.Usage == 0x05 || caps.Usage == 0x04) &&
					caps.InputReportByteLength >= 10)
				{
					const bool bt = caps.InputReportByteLength >= 78;
					found.push_back({ detail->DevicePath, pk, bt, caps.InputReportByteLength, caps.OutputReportByteLength });
				}
				HidD_FreePreparsedData(pp);
			}
		}
		CloseHandle(h);
	}
	SetupDiDestroyDeviceInfoList(devs);
	return found;
}

struct SonyHidDevice
{
	HANDLE handle = INVALID_HANDLE_VALUE;
	HANDLE read_event = nullptr;
	HANDLE write_event = nullptr;
	OVERLAPPED read_ov = {};
	OVERLAPPED write_ov = {};
	bool read_pending = false;
	bool write_pending = false;
	bool can_write = false;
	bool bluetooth = false;
	bool got_enhanced_or_usb = false;
	long long last_report_ms = 0;
	std::wstring device_path;
	PadKind kind = PadKind::None;
	USHORT input_len = 0;
	USHORT output_len = 0;
	std::vector<uint8_t> read_buf;
	std::vector<uint8_t> write_buf;
	TouchTracker touch;
	ChiakiControllerState state = {};
	bool has_state = false;

	void Close()
	{
		if (handle != INVALID_HANDLE_VALUE)
		{
			CancelIoEx(handle, nullptr);
			CloseHandle(handle);
			handle = INVALID_HANDLE_VALUE;
		}
		if (read_event) { CloseHandle(read_event); read_event = nullptr; }
		if (write_event) { CloseHandle(write_event); write_event = nullptr; }
		read_pending = false;
		write_pending = false;
		can_write = false;
		bluetooth = false;
		got_enhanced_or_usb = false;
		last_report_ms = 0;
		device_path.clear();
		kind = PadKind::None;
		input_len = 0;
		output_len = 0;
		read_buf.clear();
		write_buf.clear();
		touch.Reset();
		chiaki_controller_state_set_idle(&state);
		has_state = false;
	}

	bool HasUsbCandidate() const
	{
		for (const SonyCandidate &c : EnumSonyCandidates())
		{
			if (!c.bt && c.path != device_path) return true;
		}
		return false;
	}

	bool OpenFirstSony(bool prefer_dualsense)
	{
		Close();
		std::vector<SonyCandidate> found = EnumSonyCandidates();
		if (found.empty()) return false;

		// Rank candidates cleanly: DualSense USB > DualSense BT > DualShock 4 USB > DualShock 4 BT.
		size_t pick = 0;
		int best_score = ScoreSonyCandidate(found[0], prefer_dualsense);
		for (size_t i = 1; i < found.size(); ++i)
		{
			const int sc = ScoreSonyCandidate(found[i], prefer_dualsense);
			if (sc > best_score) { best_score = sc; pick = i; }
		}
		const SonyCandidate &c = found[pick];

		can_write = true;
		handle = CreateFileW(c.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		if (handle == INVALID_HANDLE_VALUE)
		{
			can_write = false;
			handle = CreateFileW(c.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		}
		if (handle == INVALID_HANDLE_VALUE) return false;

		device_path = c.path;
		kind = c.kind;
		bluetooth = c.bt;
		input_len = c.in_len;
		output_len = c.out_len;
		got_enhanced_or_usb = false;
		last_report_ms = NowMs();
		read_buf.assign(input_len, 0);
		write_buf.assign(std::max<size_t>(80, output_len), 0);
		touch.Reset();
		chiaki_controller_state_set_idle(&state);
		read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		write_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
		read_ov.hEvent = read_event;
		write_ov.hEvent = write_event;

		// Enable enhanced Sony Bluetooth report mode (includes IMU, touchpad, and battery/status).
		if (bluetooth)
		{
			if (kind == PadKind::DualSense)
			{
				uint8_t feat[64] = {};
				feat[0] = 0x05;
				HidD_GetFeature(handle, feat, sizeof(feat));
			}
			else if (kind == PadKind::DualShock4)
			{
				uint8_t feat[37] = {};
				feat[0] = 0x02;
				HidD_GetFeature(handle, feat, sizeof(feat));
			}
		}
		return true;
	}

	bool IssueNextRead()
	{
		if (handle == INVALID_HANDLE_VALUE) return false;
		ResetEvent(read_event);
		ZeroMemory(&read_ov, sizeof(read_ov));
		read_ov.hEvent = read_event;
		DWORD got = 0;
		if (ReadFile(handle, read_buf.data(), input_len, &got, &read_ov))
		{
			read_pending = false;
			if (got > 0)
			{
				const bool parsed = (kind == PadKind::DualSense)
					? ParseDualSenseReport(read_buf.data(), got, touch, state)
					: ParseDualShock4Report(read_buf.data(), got, touch, state);
				if (parsed)
				{
					has_state = true;
					last_report_ms = NowMs();
					if (!bluetooth || got >= 64) got_enhanced_or_usb = true;
				}
			}
			return true;
		}
		const DWORD err = GetLastError();
		if (err == ERROR_IO_PENDING)
		{
			read_pending = true;
			return true;
		}
		Close();
		return false;
	}

	bool Poll()
	{
		if (handle == INVALID_HANDLE_VALUE) return false;
		// Drain any queued HID reports non-blockingly so latency stays <= 1 tick.
		for (int iter = 0; iter < 16; ++iter)
		{
			if (read_pending)
			{
				DWORD got = 0;
				if (!GetOverlappedResult(handle, &read_ov, &got, FALSE))
				{
					const DWORD err = GetLastError();
					if (err == ERROR_IO_INCOMPLETE) return has_state;
					Close();
					return false;
				}
				read_pending = false;
				if (got > 0)
				{
					const bool parsed = (kind == PadKind::DualSense)
						? ParseDualSenseReport(read_buf.data(), got, touch, state)
						: ParseDualShock4Report(read_buf.data(), got, touch, state);
					if (parsed)
					{
						has_state = true;
						last_report_ms = NowMs();
						if (!bluetooth || got >= 64) got_enhanced_or_usb = true;
					}
				}
			}
			if (!IssueNextRead()) return false;
			if (read_pending) break;
		}
		return has_state;
	}

	void SendOutput(const PadOutputState &st)
	{
		if (handle == INVALID_HANDLE_VALUE || !can_write || write_buf.empty()) return;
		if (write_pending)
		{
			DWORD written = 0;
			if (!GetOverlappedResult(handle, &write_ov, &written, FALSE))
			{
				if (GetLastError() == ERROR_IO_INCOMPLETE) return;
			}
			write_pending = false;
		}

		size_t pkt_len = 0;
		std::fill(write_buf.begin(), write_buf.end(), 0);
		if (kind == PadKind::DualSense)
			pkt_len = BuildDualSenseOutputReport(bluetooth, st, write_buf.data(), write_buf.size());
		else if (kind == PadKind::DualShock4)
			pkt_len = BuildDualShock4OutputReport(bluetooth, st, write_buf.data(), write_buf.size());
		if (pkt_len == 0) return;
		const DWORD write_size = std::max<DWORD>(static_cast<DWORD>(pkt_len), output_len);
		if (write_size > static_cast<DWORD>(write_buf.size())) return;

		ResetEvent(write_event);
		ZeroMemory(&write_ov, sizeof(write_ov));
		write_ov.hEvent = write_event;
		DWORD written = 0;
		if (!WriteFile(handle, write_buf.data(), write_size, &written, &write_ov))
		{
			if (GetLastError() == ERROR_IO_PENDING) write_pending = true;
		}
	}
};

struct WgiReader
{
	typedef HRESULT(WINAPI *PFN_RoInitialize)(RO_INIT_TYPE);
	typedef void(WINAPI *PFN_RoUninitialize)(void);
	typedef HRESULT(WINAPI *PFN_RoGetActivationFactory)(HSTRING, REFIID, void **);
	typedef HRESULT(WINAPI *PFN_WindowsCreateStringReference)(PCWSTR, UINT32, HSTRING_HEADER *, HSTRING *);

	HMODULE combase = nullptr;
	PFN_RoInitialize pfnRoInit = nullptr;
	PFN_RoUninitialize pfnRoUninit = nullptr;
	PFN_RoGetActivationFactory pfnGetFactory = nullptr;
	PFN_WindowsCreateStringReference pfnCreateStrRef = nullptr;
	ABI::Windows::Gaming::Input::IGamepadStatics *statics = nullptr;
	bool ro_inited = false;
	int active_index = -1;
	std::vector<ChiakiControllerState> prev_states;
	std::vector<long long> slot_act_ms;

	static int16_t AxisFromUnit(double v)
	{
		if (!std::isfinite(v)) return 0;
		const double clamped = std::clamp(v, -1.0, 1.0);
		return static_cast<int16_t>(std::lround(clamped * 32767.0));
	}

	static uint8_t TriggerFromUnit(double v)
	{
		if (!std::isfinite(v)) return 0;
		const double clamped = std::clamp(v, 0.0, 1.0);
		return static_cast<uint8_t>(std::lround(clamped * 255.0));
	}

	static void ConvertWgiReading(const ABI::Windows::Gaming::Input::GamepadReading &r, ChiakiControllerState &out)
	{
		using namespace ABI::Windows::Gaming::Input;
		chiaki_controller_state_set_idle(&out);
		const unsigned int b = static_cast<unsigned int>(r.Buttons);
		if (b & GamepadButtons_A) out.buttons |= CHIAKI_CONTROLLER_BUTTON_CROSS;
		if (b & GamepadButtons_B) out.buttons |= CHIAKI_CONTROLLER_BUTTON_MOON;
		if (b & GamepadButtons_X) out.buttons |= CHIAKI_CONTROLLER_BUTTON_BOX;
		if (b & GamepadButtons_Y) out.buttons |= CHIAKI_CONTROLLER_BUTTON_PYRAMID;
		if (b & GamepadButtons_DPadLeft) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
		if (b & GamepadButtons_DPadRight) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
		if (b & GamepadButtons_DPadUp) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP;
		if (b & GamepadButtons_DPadDown) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN;
		if (b & GamepadButtons_LeftShoulder) out.buttons |= CHIAKI_CONTROLLER_BUTTON_L1;
		if (b & GamepadButtons_RightShoulder) out.buttons |= CHIAKI_CONTROLLER_BUTTON_R1;
		if (b & GamepadButtons_LeftThumbstick) out.buttons |= CHIAKI_CONTROLLER_BUTTON_L3;
		if (b & GamepadButtons_RightThumbstick) out.buttons |= CHIAKI_CONTROLLER_BUTTON_R3;
		if (b & GamepadButtons_Menu) out.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
		if (b & GamepadButtons_View) out.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;

		out.l2_state = TriggerFromUnit(r.LeftTrigger);
		out.r2_state = TriggerFromUnit(r.RightTrigger);
		out.left_x = AxisFromUnit(r.LeftThumbstickX);
		out.left_y = AxisFromUnit(-r.LeftThumbstickY);   // WGI +1 is UP; Chiaki -32767 is UP
		out.right_x = AxisFromUnit(r.RightThumbstickX);
		out.right_y = AxisFromUnit(-r.RightThumbstickY); // WGI +1 is UP; Chiaki -32767 is UP
	}

	bool Init()
	{
		Shutdown();
		combase = LoadLibraryW(L"combase.dll");
		if (!combase) return false;
		pfnRoInit = reinterpret_cast<PFN_RoInitialize>(GetProcAddress(combase, "RoInitialize"));
		pfnRoUninit = reinterpret_cast<PFN_RoUninitialize>(GetProcAddress(combase, "RoUninitialize"));
		pfnGetFactory = reinterpret_cast<PFN_RoGetActivationFactory>(GetProcAddress(combase, "RoGetActivationFactory"));
		pfnCreateStrRef = reinterpret_cast<PFN_WindowsCreateStringReference>(GetProcAddress(combase, "WindowsCreateStringReference"));
		if (!pfnRoInit || !pfnGetFactory || !pfnCreateStrRef) { Shutdown(); return false; }

		const HRESULT hrInit = pfnRoInit(RO_INIT_MULTITHREADED);
		if (hrInit == S_OK || hrInit == S_FALSE) ro_inited = true;
		else if (hrInit != RPC_E_CHANGED_MODE) { Shutdown(); return false; }

		HSTRING_HEADER hdr = {};
		HSTRING cls = nullptr;
		const wchar_t kClassName[] = L"Windows.Gaming.Input.Gamepad";
		if (FAILED(pfnCreateStrRef(kClassName, static_cast<UINT32>(_countof(kClassName) - 1), &hdr, &cls)))
		{
			Shutdown();
			return false;
		}
		if (FAILED(pfnGetFactory(cls, __uuidof(ABI::Windows::Gaming::Input::IGamepadStatics), reinterpret_cast<void **>(&statics))) || !statics)
		{
			Shutdown();
			return false;
		}
		return true;
	}

	void Shutdown()
	{
		if (statics)
		{
			SetVibration(0, 0);
			statics->Release();
			statics = nullptr;
		}
		if (ro_inited && pfnRoUninit) pfnRoUninit();
		ro_inited = false;
		pfnRoInit = nullptr;
		pfnRoUninit = nullptr;
		pfnGetFactory = nullptr;
		pfnCreateStrRef = nullptr;
		if (combase)
		{
			FreeLibrary(combase);
			combase = nullptr;
		}
		active_index = -1;
		prev_states.clear();
		slot_act_ms.clear();
	}

	bool Poll(ChiakiControllerState &out, long long now_ms)
	{
		chiaki_controller_state_set_idle(&out);
		if (!statics) return false;
		__FIVectorView_1_Windows__CGaming__CInput__CGamepad *view = nullptr;
		if (FAILED(statics->get_Gamepads(&view)) || !view) return false;

		UINT32 count = 0;
		if (FAILED(view->get_Size(&count)) || count == 0)
		{
			view->Release();
			active_index = -1;
			prev_states.clear();
			slot_act_ms.clear();
			return false;
		}

		if (prev_states.size() != count)
		{
			prev_states.resize(count);
			for (auto &ps : prev_states) chiaki_controller_state_set_idle(&ps);
			slot_act_ms.assign(count, 0);
			if (active_index >= static_cast<int>(count)) active_index = -1;
		}

		int best_idx = -1;
		long long best_act = -1;
		std::vector<ChiakiControllerState> cur_states(count);
		std::vector<bool> valid_slot(count, false);

		for (UINT32 i = 0; i < count; ++i)
		{
			ABI::Windows::Gaming::Input::IGamepad *gp = nullptr;
			if (SUCCEEDED(view->GetAt(i, &gp)) && gp)
			{
				ABI::Windows::Gaming::Input::GamepadReading r = {};
				if (SUCCEEDED(gp->GetCurrentReading(&r)))
				{
					ConvertWgiReading(r, cur_states[i]);
					valid_slot[i] = true;
					if (StateChangedSignificantly(cur_states[i], prev_states[i]))
					{
						slot_act_ms[i] = now_ms;
						prev_states[i] = cur_states[i];
					}
					else if (HasSignificantInput(cur_states[i]) && slot_act_ms[i] == 0)
					{
						slot_act_ms[i] = now_ms;
					}
					if (slot_act_ms[i] > best_act)
					{
						best_act = slot_act_ms[i];
						best_idx = static_cast<int>(i);
					}
				}
				gp->Release();
			}
		}
		view->Release();

		int chosen = -1;
		if (best_idx >= 0 && best_act > 0) chosen = best_idx;
		else if (active_index >= 0 && active_index < static_cast<int>(count) && valid_slot[active_index]) chosen = active_index;
		else
		{
			for (UINT32 i = 0; i < count; ++i)
				if (valid_slot[i]) { chosen = static_cast<int>(i); break; }
		}
		if (chosen < 0) return false;
		active_index = chosen;
		out = cur_states[chosen];
		return true;
	}

	void SetVibration(uint8_t left, uint8_t right)
	{
		if (!statics) return;
		__FIVectorView_1_Windows__CGaming__CInput__CGamepad *view = nullptr;
		if (FAILED(statics->get_Gamepads(&view)) || !view) return;
		UINT32 count = 0;
		if (SUCCEEDED(view->get_Size(&count)) && count > 0)
		{
			const UINT32 idx = (active_index >= 0 && static_cast<UINT32>(active_index) < count) ? static_cast<UINT32>(active_index) : 0;
			ABI::Windows::Gaming::Input::IGamepad *gp = nullptr;
			if (SUCCEEDED(view->GetAt(idx, &gp)) && gp)
			{
				ABI::Windows::Gaming::Input::GamepadVibration vib = {};
				vib.LeftMotor = static_cast<double>(left) / 255.0;
				vib.RightMotor = static_cast<double>(right) / 255.0;
				gp->put_Vibration(vib);
				gp->Release();
			}
		}
		view->Release();
	}
};

struct XboxHidDevice
{
	struct AxisCap
	{
		bool present = false;
		USAGE page = 0;
		USAGE usage = 0;
		LONG lmin = 0;
		LONG lmax = 0;
	};

	HANDLE handle = INVALID_HANDLE_VALUE;
	HANDLE read_event = nullptr;
	HANDLE write_event = nullptr;
	OVERLAPPED read_ov = {};
	OVERLAPPED write_ov = {};
	bool read_pending = false;
	bool write_pending = false;
	bool can_write = false;
	PHIDP_PREPARSED_DATA preparsed = nullptr;
	USHORT input_len = 0;
	USHORT output_len = 0;
	std::vector<uint8_t> read_buf;
	std::vector<uint8_t> write_buf;
	ChiakiControllerState state = {};
	bool has_state = false;

	AxisCap lx, ly, rx, ry, lt, rt, hat;
	bool combined_z_triggers = false;
	bool fw5_ble_buttons = false;
	bool has_consumer_page = false;

	void Close()
	{
		if (handle != INVALID_HANDLE_VALUE)
		{
			CancelIoEx(handle, nullptr);
			CloseHandle(handle);
			handle = INVALID_HANDLE_VALUE;
		}
		if (preparsed)
		{
			HidD_FreePreparsedData(preparsed);
			preparsed = nullptr;
		}
		if (read_event) { CloseHandle(read_event); read_event = nullptr; }
		if (write_event) { CloseHandle(write_event); write_event = nullptr; }
		read_pending = false;
		write_pending = false;
		can_write = false;
		input_len = 0;
		output_len = 0;
		read_buf.clear();
		write_buf.clear();
		lx = ly = rx = ry = lt = rt = hat = AxisCap{};
		combined_z_triggers = false;
		fw5_ble_buttons = false;
		has_consumer_page = false;
		chiaki_controller_state_set_idle(&state);
		has_state = false;
	}

	bool OpenFirstXboxHid()
	{
		Close();
		GUID hid_guid = {};
		HidD_GetHidGuid(&hid_guid);
		HDEVINFO devs = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
		if (devs == INVALID_HANDLE_VALUE) return false;

		std::wstring picked_path;
		USHORT in_len = 0, out_len = 0;

		SP_DEVICE_INTERFACE_DATA did = {};
		did.cbSize = sizeof(did);
		for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, nullptr, &hid_guid, idx, &did); ++idx)
		{
			DWORD needed = 0;
			SetupDiGetDeviceInterfaceDetailW(devs, &did, nullptr, 0, &needed, nullptr);
			if (needed == 0) continue;
			std::vector<uint8_t> detail_buf(needed);
			auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(detail_buf.data());
			detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
			if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, detail, needed, nullptr, nullptr)) continue;

			HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (h == INVALID_HANDLE_VALUE) continue;

			HIDD_ATTRIBUTES attr = {};
			attr.Size = sizeof(attr);
			if (HidD_GetAttributes(h, &attr) && attr.VendorID == kMicrosoftVid)
			{
				PHIDP_PREPARSED_DATA pp = nullptr;
				HIDP_CAPS caps = {};
				if (HidD_GetPreparsedData(h, &pp))
				{
					if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS &&
						caps.UsagePage == 0x01 && (caps.Usage == 0x05 || caps.Usage == 0x04) &&
						caps.InputReportByteLength >= 10)
					{
						picked_path = detail->DevicePath;
						in_len = caps.InputReportByteLength;
						out_len = caps.OutputReportByteLength;
					}
					HidD_FreePreparsedData(pp);
				}
			}
			CloseHandle(h);
			if (!picked_path.empty()) break;
		}
		SetupDiDestroyDeviceInfoList(devs);
		if (picked_path.empty()) return false;

		can_write = true;
		handle = CreateFileW(picked_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		if (handle == INVALID_HANDLE_VALUE)
		{
			can_write = false;
			handle = CreateFileW(picked_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		}
		if (handle == INVALID_HANDLE_VALUE) return false;
		if (!HidD_GetPreparsedData(handle, &preparsed)) { Close(); return false; }

		HIDP_CAPS caps = {};
		if (HidP_GetCaps(preparsed, &caps) != HIDP_STATUS_SUCCESS) { Close(); return false; }

		AxisCap ax_z, ax_rx, ax_ry, ax_rz, ax_brake, ax_accel;
		if (caps.NumberInputValueCaps > 0)
		{
			USHORT vc_count = caps.NumberInputValueCaps;
			std::vector<HIDP_VALUE_CAPS> vcs(vc_count);
			if (HidP_GetValueCaps(HidP_Input, vcs.data(), &vc_count, preparsed) == HIDP_STATUS_SUCCESS)
			{
				for (USHORT i = 0; i < vc_count; ++i)
				{
					const HIDP_VALUE_CAPS &v = vcs[i];
					if (v.IsRange) continue;
					AxisCap cap{ true, v.UsagePage, v.NotRange.Usage, v.LogicalMin, v.LogicalMax };
					if (v.UsagePage == 0x01)
					{
						if (v.NotRange.Usage == 0x30) lx = cap;
						else if (v.NotRange.Usage == 0x31) ly = cap;
						else if (v.NotRange.Usage == 0x32) ax_z = cap;
						else if (v.NotRange.Usage == 0x33) ax_rx = cap;
						else if (v.NotRange.Usage == 0x34) ax_ry = cap;
						else if (v.NotRange.Usage == 0x35) ax_rz = cap;
						else if (v.NotRange.Usage == 0x39) hat = cap;
					}
					else if (v.UsagePage == 0x02)
					{
						if (v.NotRange.Usage == 0xC5) ax_brake = cap;
						else if (v.NotRange.Usage == 0xC4) ax_accel = cap;
					}
				}
			}
		}

		if (ax_brake.present && ax_accel.present)
		{
			lt = ax_brake;
			rt = ax_accel;
			if (ax_rx.present && ax_ry.present) { rx = ax_rx; ry = ax_ry; }
			else if (ax_z.present && ax_rz.present) { rx = ax_z; ry = ax_rz; }
		}
		else if (ax_rx.present && ax_ry.present)
		{
			rx = ax_rx;
			ry = ax_ry;
			if (ax_z.present && ax_rz.present) { lt = ax_z; rt = ax_rz; }
			else if (ax_z.present) { lt = ax_z; combined_z_triggers = true; }
		}
		else if (ax_z.present && ax_rz.present)
		{
			rx = ax_z;
			ry = ax_rz;
		}

		if (caps.NumberInputButtonCaps > 0)
		{
			USHORT bc_count = caps.NumberInputButtonCaps;
			std::vector<HIDP_BUTTON_CAPS> bcs(bc_count);
			if (HidP_GetButtonCaps(HidP_Input, bcs.data(), &bc_count, preparsed) == HIDP_STATUS_SUCCESS)
			{
				bool has_3 = false, has_6 = false;
				USHORT max_btn = 0;
				for (USHORT i = 0; i < bc_count; ++i)
				{
					const HIDP_BUTTON_CAPS &b = bcs[i];
					if (b.UsagePage == 0x0C) has_consumer_page = true;
					if (b.UsagePage != 0x09) continue;
					const USHORT u0 = b.IsRange ? b.Range.UsageMin : b.NotRange.Usage;
					const USHORT u1 = b.IsRange ? b.Range.UsageMax : b.NotRange.Usage;
					if (u0 <= 3 && u1 >= 3) has_3 = true;
					if (u0 <= 6 && u1 >= 6) has_6 = true;
					if (u1 > max_btn) max_btn = u1;
				}
				fw5_ble_buttons = (max_btn >= 14 && !has_3 && !has_6);
			}
		}

		input_len = in_len;
		output_len = out_len;
		read_buf.assign(input_len, 0);
		write_buf.assign(std::max<size_t>(16, output_len), 0);
		chiaki_controller_state_set_idle(&state);
		read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		write_event = CreateEventW(nullptr, TRUE, TRUE, nullptr);
		read_ov.hEvent = read_event;
		write_ov.hEvent = write_event;
		return true;
	}

	double ReadAxisNorm01(const AxisCap &c, const uint8_t *buf, ULONG len) const
	{
		if (!c.present || c.lmax <= c.lmin) return 0.0;
		if (c.lmin < 0)
		{
			LONG sval = 0;
			if (HidP_GetScaledUsageValue(HidP_Input, c.page, 0, c.usage, &sval, preparsed, const_cast<PCHAR>(reinterpret_cast<const char *>(buf)), len) != HIDP_STATUS_SUCCESS)
				return 0.5;
			return std::clamp(static_cast<double>(sval - c.lmin) / static_cast<double>(c.lmax - c.lmin), 0.0, 1.0);
		}
		ULONG raw = 0;
		if (HidP_GetUsageValue(HidP_Input, c.page, 0, c.usage, &raw, preparsed, const_cast<PCHAR>(reinterpret_cast<const char *>(buf)), len) != HIDP_STATUS_SUCCESS)
			return 0.5;
		return std::clamp(static_cast<double>(static_cast<LONGLONG>(raw) - c.lmin) / static_cast<double>(c.lmax - c.lmin), 0.0, 1.0);
	}

	int16_t ReadSignedStick(const AxisCap &c, const uint8_t *buf, ULONG len) const
	{
		if (!c.present || c.lmax <= c.lmin) return 0;
		const double n = ReadAxisNorm01(c, buf, len) * 2.0 - 1.0;
		return static_cast<int16_t>(std::lround(std::clamp(n, -1.0, 1.0) * 32767.0));
	}

	void ParseReport(const uint8_t *buf, DWORD got)
	{
		if (!preparsed || !buf || got == 0) return;
		ChiakiControllerState out = {};
		chiaki_controller_state_set_idle(&out);

		out.left_x = ReadSignedStick(lx, buf, got);
		out.left_y = ReadSignedStick(ly, buf, got);
		out.right_x = ReadSignedStick(rx, buf, got);
		out.right_y = ReadSignedStick(ry, buf, got);

		if (combined_z_triggers && lt.present)
		{
			const double zn = ReadAxisNorm01(lt, buf, got) * 2.0 - 1.0;
			if (zn > 0.05) out.l2_state = static_cast<uint8_t>(std::lround(std::min(1.0, zn) * 255.0));
			else if (zn < -0.05) out.r2_state = static_cast<uint8_t>(std::lround(std::min(1.0, -zn) * 255.0));
		}
		else
		{
			if (lt.present) out.l2_state = static_cast<uint8_t>(std::lround(ReadAxisNorm01(lt, buf, got) * 255.0));
			if (rt.present) out.r2_state = static_cast<uint8_t>(std::lround(ReadAxisNorm01(rt, buf, got) * 255.0));
		}

		if (hat.present)
		{
			ULONG hval = 0;
			if (HidP_GetUsageValue(HidP_Input, hat.page, 0, hat.usage, &hval, preparsed, const_cast<PCHAR>(reinterpret_cast<const char *>(buf)), got) == HIDP_STATUS_SUCCESS)
			{
				const LONG rel = static_cast<LONG>(hval) - hat.lmin;
				if (rel >= 0 && rel <= 7) ApplyDpadHat(static_cast<uint8_t>(rel), out);
			}
		}

		USAGE usages[32] = {};
		ULONG ucount = _countof(usages);
		if (HidP_GetUsages(HidP_Input, 0x09, 0, usages, &ucount, preparsed, const_cast<PCHAR>(reinterpret_cast<const char *>(buf)), got) == HIDP_STATUS_SUCCESS)
		{
			for (ULONG i = 0; i < ucount; ++i)
			{
				const USAGE u = usages[i];
				if (fw5_ble_buttons)
				{
					switch (u)
					{
					case 1: out.buttons |= CHIAKI_CONTROLLER_BUTTON_CROSS; break;
					case 2: out.buttons |= CHIAKI_CONTROLLER_BUTTON_MOON; break;
					case 4: out.buttons |= CHIAKI_CONTROLLER_BUTTON_BOX; break;
					case 5: out.buttons |= CHIAKI_CONTROLLER_BUTTON_PYRAMID; break;
					case 7: out.buttons |= CHIAKI_CONTROLLER_BUTTON_L1; break;
					case 8: out.buttons |= CHIAKI_CONTROLLER_BUTTON_R1; break;
					case 11: out.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS; break;
					case 12: if (!has_consumer_page) out.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD; break;
					case 14: out.buttons |= CHIAKI_CONTROLLER_BUTTON_L3; break;
					case 15: out.buttons |= CHIAKI_CONTROLLER_BUTTON_R3; break;
					default: break;
					}
				}
				else
				{
					switch (u)
					{
					case 1: out.buttons |= CHIAKI_CONTROLLER_BUTTON_CROSS; break;
					case 2: out.buttons |= CHIAKI_CONTROLLER_BUTTON_MOON; break;
					case 3: out.buttons |= CHIAKI_CONTROLLER_BUTTON_BOX; break;
					case 4: out.buttons |= CHIAKI_CONTROLLER_BUTTON_PYRAMID; break;
					case 5: out.buttons |= CHIAKI_CONTROLLER_BUTTON_L1; break;
					case 6: out.buttons |= CHIAKI_CONTROLLER_BUTTON_R1; break;
					case 7: out.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD; break;
					case 8: out.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS; break;
					case 9: out.buttons |= CHIAKI_CONTROLLER_BUTTON_L3; break;
					case 10: out.buttons |= CHIAKI_CONTROLLER_BUTTON_R3; break;
					case 11: out.buttons |= CHIAKI_CONTROLLER_BUTTON_PS; break;
					case 12: out.buttons |= CHIAKI_CONTROLLER_BUTTON_SHARE; break;
					default: break;
					}
				}
			}
		}

		if (has_consumer_page)
		{
			USAGE cusages[16] = {};
			ULONG ccount = _countof(cusages);
			if (HidP_GetUsages(HidP_Input, 0x0C, 0, cusages, &ccount, preparsed, const_cast<PCHAR>(reinterpret_cast<const char *>(buf)), got) == HIDP_STATUS_SUCCESS)
			{
				for (ULONG i = 0; i < ccount; ++i)
				{
					if (cusages[i] == 0x0223) out.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
					else if (cusages[i] == 0x0224) out.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
					else if (cusages[i] == 0x00B2) out.buttons |= CHIAKI_CONTROLLER_BUTTON_SHARE;
				}
			}
		}

		state = out;
		has_state = true;
	}

	bool IssueNextRead()
	{
		if (handle == INVALID_HANDLE_VALUE) return false;
		ResetEvent(read_event);
		ZeroMemory(&read_ov, sizeof(read_ov));
		read_ov.hEvent = read_event;
		DWORD got = 0;
		if (ReadFile(handle, read_buf.data(), input_len, &got, &read_ov))
		{
			read_pending = false;
			if (got > 0) ParseReport(read_buf.data(), got);
			return true;
		}
		if (GetLastError() == ERROR_IO_PENDING) { read_pending = true; return true; }
		Close();
		return false;
	}

	bool Poll()
	{
		if (handle == INVALID_HANDLE_VALUE) return false;
		for (int iter = 0; iter < 16; ++iter)
		{
			if (read_pending)
			{
				DWORD got = 0;
				if (!GetOverlappedResult(handle, &read_ov, &got, FALSE))
				{
					if (GetLastError() == ERROR_IO_INCOMPLETE) return has_state;
					Close();
					return false;
				}
				read_pending = false;
				if (got > 0) ParseReport(read_buf.data(), got);
			}
			if (!IssueNextRead()) return false;
			if (read_pending) break;
		}
		return has_state;
	}

	void SendRumble(uint8_t left, uint8_t right)
	{
		if (handle == INVALID_HANDLE_VALUE || !can_write || output_len < 9 || write_buf.size() < 9) return;
		if (write_pending)
		{
			DWORD written = 0;
			if (!GetOverlappedResult(handle, &write_ov, &written, FALSE))
			{
				if (GetLastError() == ERROR_IO_INCOMPLETE) return;
			}
			write_pending = false;
		}
		std::fill(write_buf.begin(), write_buf.end(), 0);
		write_buf[0] = 0x03;
		write_buf[1] = 0x03;
		write_buf[4] = static_cast<uint8_t>(static_cast<int>(left) * 100 / 255);
		write_buf[5] = static_cast<uint8_t>(static_cast<int>(right) * 100 / 255);
		write_buf[6] = (left || right) ? 0xFF : 0x00;

		ResetEvent(write_event);
		ZeroMemory(&write_ov, sizeof(write_ov));
		write_ov.hEvent = write_event;
		DWORD written = 0;
		const DWORD write_size = std::max<DWORD>(9, output_len);
		if (write_size <= static_cast<DWORD>(write_buf.size()) &&
			!WriteFile(handle, write_buf.data(), write_size, &written, &write_ov))
		{
			if (GetLastError() == ERROR_IO_PENDING) write_pending = true;
		}
	}
};

struct PadManager
{
	enum class XboxBackend { None, XInput, Wgi, XboxHid };

	HMODULE xi_mod = nullptr;
	PFN_XInputGetStateEx get_ex = nullptr;
	SonyHidDevice sony;
	WgiReader wgi;
	XboxHidDevice xbox_hid;
	long long last_hid_scan_ms = 0;
	long long last_xbox_hid_scan_ms = 0;
	int active_xinput_user = -1;
	int last_xi_user = -1;
	XboxBackend active_xbox_backend = XboxBackend::None;
	PadKind last_active_kind = PadKind::None;
	long long last_output_sent_ms = 0;
	bool was_menu_combo = false;

	ChiakiControllerState prev_xi_slots[XUSER_MAX_COUNT] = {};
	bool has_xi_slot_prev[XUSER_MAX_COUNT] = {};
	long long xi_slot_act_ms[XUSER_MAX_COUNT] = {};

	ChiakiControllerState prev_xi = {}, prev_wgi = {};
	bool has_prev_xi = false, has_prev_wgi = false;
	long long xi_last_act_ms = 0, wgi_last_act_ms = 0;

	ChiakiControllerState prev_sony = {}, prev_xbox = {}, prev_gen = {};
	bool has_prev_sony = false, has_prev_xbox = false, has_prev_gen = false;
	long long sony_act_ms = 0, xbox_act_ms = 0, gen_act_ms = 0;

	std::mutex out_lock;
	PadOutputState out_state;
	bool out_dirty = false;

	void Init()
	{
		if (!xi_mod)
		{
			xi_mod = LoadLibraryW(L"xinput1_4.dll");
			get_ex = xi_mod ? reinterpret_cast<PFN_XInputGetStateEx>(GetProcAddress(xi_mod, reinterpret_cast<LPCSTR>(100))) : nullptr;
		}
		last_hid_scan_ms = 0;
		last_xbox_hid_scan_ms = 0;
		active_xinput_user = -1;
		last_xi_user = -1;
		active_xbox_backend = XboxBackend::None;
		last_active_kind = PadKind::None;
		was_menu_combo = false;
		for (int i = 0; i < XUSER_MAX_COUNT; ++i)
		{
			chiaki_controller_state_set_idle(&prev_xi_slots[i]);
			has_xi_slot_prev[i] = false;
			xi_slot_act_ms[i] = 0;
		}
		chiaki_controller_state_set_idle(&prev_xi);
		chiaki_controller_state_set_idle(&prev_wgi);
		chiaki_controller_state_set_idle(&prev_sony);
		chiaki_controller_state_set_idle(&prev_xbox);
		chiaki_controller_state_set_idle(&prev_gen);
		has_prev_xi = has_prev_wgi = false;
		xi_last_act_ms = wgi_last_act_ms = 0;
		has_prev_sony = has_prev_xbox = has_prev_gen = false;
		sony_act_ms = xbox_act_ms = gen_act_ms = 0;

		wgi.Init();
		sony.OpenFirstSony(true);
		last_hid_scan_ms = NowMs();
	}

	void Shutdown()
	{
		// Best-effort turn off rumble before closing handle
		if (sony.handle != INVALID_HANDLE_VALUE)
		{
			PadOutputState off;
			sony.SendOutput(off);
		}
		if (active_xinput_user >= 0)
		{
			XINPUT_VIBRATION v = {};
			XInputSetState(static_cast<DWORD>(active_xinput_user), &v);
		}
		xbox_hid.SendRumble(0, 0);
		wgi.Shutdown();
		xbox_hid.Close();
		sony.Close();
		if (xi_mod)
		{
			FreeLibrary(xi_mod);
			xi_mod = nullptr;
			get_ex = nullptr;
		}
	}

	static void ConvertXInputGamepad(const XINPUT_GAMEPAD &p, ChiakiControllerState &out, bool &guide_and_start)
	{
		chiaki_controller_state_set_idle(&out);
		const WORD b = p.wButtons;
		const bool guide = (b & 0x0400) != 0;
		guide_and_start = guide && ((b & XINPUT_GAMEPAD_START) != 0);

		static const struct { WORD x; uint32_t c; } kMap[] = {
			{ XINPUT_GAMEPAD_A, CHIAKI_CONTROLLER_BUTTON_CROSS },
			{ XINPUT_GAMEPAD_B, CHIAKI_CONTROLLER_BUTTON_MOON },
			{ XINPUT_GAMEPAD_X, CHIAKI_CONTROLLER_BUTTON_BOX },
			{ XINPUT_GAMEPAD_Y, CHIAKI_CONTROLLER_BUTTON_PYRAMID },
			{ XINPUT_GAMEPAD_DPAD_LEFT, CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT },
			{ XINPUT_GAMEPAD_DPAD_RIGHT, CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT },
			{ XINPUT_GAMEPAD_DPAD_UP, CHIAKI_CONTROLLER_BUTTON_DPAD_UP },
			{ XINPUT_GAMEPAD_DPAD_DOWN, CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN },
			{ XINPUT_GAMEPAD_LEFT_SHOULDER, CHIAKI_CONTROLLER_BUTTON_L1 },
			{ XINPUT_GAMEPAD_RIGHT_SHOULDER, CHIAKI_CONTROLLER_BUTTON_R1 },
			{ XINPUT_GAMEPAD_LEFT_THUMB, CHIAKI_CONTROLLER_BUTTON_L3 },
			{ XINPUT_GAMEPAD_RIGHT_THUMB, CHIAKI_CONTROLLER_BUTTON_R3 },
			{ XINPUT_GAMEPAD_START, CHIAKI_CONTROLLER_BUTTON_OPTIONS }
		};
		for (const auto &m : kMap) if (b & m.x) out.buttons |= m.c;
		if (b & XINPUT_GAMEPAD_BACK)
			out.buttons |= guide ? CHIAKI_CONTROLLER_BUTTON_SHARE : CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
		else if (guide)
			out.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
		out.l2_state = p.bLeftTrigger;
		out.r2_state = p.bRightTrigger;
		out.left_x = p.sThumbLX;
		// (issue #116) Full down is -32768: negated it is +32768, which wrapped to -32768 (full UP) in int16.
		out.left_y = static_cast<int16_t>(std::clamp(-static_cast<int>(p.sThumbLY), -32767, 32767));
		out.right_x = p.sThumbRX;
		out.right_y = static_cast<int16_t>(std::clamp(-static_cast<int>(p.sThumbRY), -32767, 32767));
	}

	bool ReadXInput(ChiakiControllerState &out, bool &guide_and_start, int &user_out, long long now_ms)
	{
		chiaki_controller_state_set_idle(&out);
		guide_and_start = false;
		user_out = -1;

		bool any_conn = false;
		int first_conn = -1;
		int best_conn = -1;
		long long best_act = 0;
		bool remember_conn = false;
		ChiakiControllerState states[XUSER_MAX_COUNT] = {};
		bool combos[XUSER_MAX_COUNT] = {};

		for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
		{
			XINPUT_STATE xs = {};
			const DWORD rc = get_ex ? get_ex(i, &xs) : XInputGetState(i, &xs);
			if (rc != ERROR_SUCCESS)
			{
				has_xi_slot_prev[i] = false;
				xi_slot_act_ms[i] = 0;
				continue;
			}
			any_conn = true;
			if (first_conn < 0) first_conn = static_cast<int>(i);
			if (static_cast<int>(i) == last_xi_user) remember_conn = true;
			ConvertXInputGamepad(xs.Gamepad, states[i], combos[i]);

			if (!has_xi_slot_prev[i])
			{
				has_xi_slot_prev[i] = true;
				prev_xi_slots[i] = states[i];
				if (HasSignificantInput(states[i])) xi_slot_act_ms[i] = now_ms;
			}
			else if (StateChangedSignificantly(states[i], prev_xi_slots[i]))
			{
				prev_xi_slots[i] = states[i];
				xi_slot_act_ms[i] = now_ms;
			}

			if (xi_slot_act_ms[i] > best_act ||
				(xi_slot_act_ms[i] == best_act && best_act > 0 && static_cast<int>(i) == last_xi_user))
			{
				best_act = xi_slot_act_ms[i];
				best_conn = static_cast<int>(i);
			}
		}
		if (!any_conn)
		{
			last_xi_user = -1;
			return false;
		}
		const int chosen = best_conn >= 0 ? best_conn : (remember_conn ? last_xi_user : first_conn);
		last_xi_user = chosen;
		user_out = chosen;
		out = states[chosen];
		guide_and_start = combos[chosen];
		return true;
	}

	// (issue #121) An XInput pad that is not Microsoft's own (MSI Claw, ROG Ally, Legion Go, third-party pads)
	// also shows in WinMM, with the XInput layout: 10 buttons, X/Y left, U/R right, Z both triggers, a POV.
	// Read with the generic DirectInput layout, its L3 became SHARE (View: GTA's map) and its right stick
	// came from the triggers' Z axis.
	static bool LooksLikeXInputLayout(const JOYCAPSW &caps)
	{
		const DWORD need = JOYCAPS_HASZ | JOYCAPS_HASR | JOYCAPS_HASU | JOYCAPS_HASPOV;
		if (caps.wNumButtons == 10 && (caps.wCaps & need) == need) return true;
		std::wstring name(caps.szPname);
		for (auto &ch : name) ch = static_cast<wchar_t>(towlower(ch));
		return name.find(L"xinput") != std::wstring::npos || name.find(L"xbox") != std::wstring::npos;
	}

	static void ConvertWinMMState(const JOYINFOEX &ji, const JOYCAPSW &caps, ChiakiControllerState &out)
	{
		chiaki_controller_state_set_idle(&out);
		auto mapNorm = [](DWORD val, UINT mn, UINT mx) -> double {
			if (mx <= mn) return 0.0;
			return std::clamp((static_cast<double>(val - mn) / static_cast<double>(mx - mn)) * 2.0 - 1.0, -1.0, 1.0);
		};
		auto mapAxis = [&](DWORD val, UINT mn, UINT mx) -> int16_t {
			return static_cast<int16_t>(std::lround(mapNorm(val, mn, mx) * 32767.0));
		};
		const bool is_xbox = (caps.wMid == kMicrosoftVid) || LooksLikeXInputLayout(caps);

		out.left_x = mapAxis(ji.dwXpos, caps.wXmin, caps.wXmax);
		out.left_y = mapAxis(ji.dwYpos, caps.wYmin, caps.wYmax);
		if (is_xbox && (caps.wCaps & JOYCAPS_HASU) && (caps.wCaps & JOYCAPS_HASR))
		{
			out.right_x = mapAxis(ji.dwUpos, caps.wUmin, caps.wUmax);
			out.right_y = mapAxis(ji.dwRpos, caps.wRmin, caps.wRmax);
			if (caps.wCaps & JOYCAPS_HASZ)
			{
				const double zn = mapNorm(ji.dwZpos, caps.wZmin, caps.wZmax);
				if (zn > 0.05) out.l2_state = static_cast<uint8_t>(std::lround(std::min(1.0, zn) * 255.0));
				else if (zn < -0.05) out.r2_state = static_cast<uint8_t>(std::lround(std::min(1.0, -zn) * 255.0));
			}
		}
		else
		{
			if (caps.wCaps & JOYCAPS_HASZ) out.right_x = mapAxis(ji.dwZpos, caps.wZmin, caps.wZmax);
			if (caps.wCaps & JOYCAPS_HASR) out.right_y = mapAxis(ji.dwRpos, caps.wRmin, caps.wRmax);
		}
		if ((caps.wCaps & JOYCAPS_HASPOV) && ji.dwPOV != JOY_POVCENTERED)
		{
			const DWORD deg = ji.dwPOV / 100;
			if (deg <= 22 || deg >= 337) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP;
			else if (deg < 67) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
			else if (deg <= 112) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
			else if (deg < 157) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
			else if (deg <= 202) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN;
			else if (deg < 247) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
			else if (deg <= 292) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
			else if (deg < 337) out.buttons |= CHIAKI_CONTROLLER_BUTTON_DPAD_UP | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
		}
		const DWORD b = ji.dwButtons;
		if (b & (1u << 0)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_CROSS;
		if (b & (1u << 1)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_MOON;
		if (b & (1u << 2)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_BOX;
		if (b & (1u << 3)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_PYRAMID;
		if (b & (1u << 4)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_L1;
		if (b & (1u << 5)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_R1;
		if (is_xbox)
		{
			if (b & (1u << 6)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
			if (b & (1u << 7)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
			if (b & (1u << 8)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_L3;
			if (b & (1u << 9)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_R3;
			if (b & (1u << 10)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
		}
		else
		{
			if (b & (1u << 6)) out.l2_state = 255;
			if (b & (1u << 7)) out.r2_state = 255;
			if (b & (1u << 8)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_SHARE;
			if (b & (1u << 9)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
			if (b & (1u << 10)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_L3;
			if (b & (1u << 11)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_R3;
			if (b & (1u << 12)) out.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
		}
	}

	bool ReadGenericWinMM(ChiakiControllerState &out, bool skip_sony_vid, bool skip_xbox_vid)
	{
		chiaki_controller_state_set_idle(&out);
		bool has_real = false;
		ChiakiControllerState first_real = {};
		bool has_active_real = false;
		ChiakiControllerState active_real = {};
		bool has_active_virt = false;
		ChiakiControllerState active_virt = {};

		for (UINT id = 0; id < 16; ++id)
		{
			JOYINFOEX ji = {};
			ji.dwSize = sizeof(ji);
			ji.dwFlags = JOY_RETURNALL;
			if (joyGetPosEx(id, &ji) != JOYERR_NOERROR) continue;

			JOYCAPSW caps = {};
			if (joyGetDevCapsW(id, &caps, sizeof(caps)) != JOYERR_NOERROR) continue;
			if (skip_sony_vid && caps.wMid == kSonyVid) continue;
			// (issue #121) With an XInput pad already read, its WinMM twin must not compete with it.
			if (skip_xbox_vid && (caps.wMid == kMicrosoftVid || LooksLikeXInputLayout(caps))) continue;

			ChiakiControllerState cand = {};
			ConvertWinMMState(ji, caps, cand);
			const bool is_virt = IsVirtualJoystick(caps.wMid, caps.wPid, caps.szPname);
			const bool active = HasSignificantInput(cand);

			if (!is_virt)
			{
				if (!has_real) { has_real = true; first_real = cand; }
				if (active && !has_active_real) { has_active_real = true; active_real = cand; }
			}
			else if (active && !has_active_virt)
			{
				has_active_virt = true;
				active_virt = cand;
			}
		}

		if (has_active_real) { out = active_real; return true; }
		if (has_real) { out = first_real; return true; }
		if (has_active_virt) { out = active_virt; return true; }
		return false;
	}

	static void UpdateActivity(bool connected, const ChiakiControllerState &cur, ChiakiControllerState &prev,
		bool &has_prev, long long &act_ms, long long now_ms)
	{
		if (!connected)
		{
			has_prev = false;
			act_ms = 0;
			chiaki_controller_state_set_idle(&prev);
			return;
		}
		if (!has_prev)
		{
			has_prev = true;
			prev = cur;
			if (HasSignificantInput(cur)) act_ms = now_ms;
		}
		else if (StateChangedSignificantly(cur, prev))
		{
			prev = cur;
			act_ms = now_ms;
		}
	}

	bool Poll(ChiakiControllerState &out, bool &menu_combo_pressed, PadKind &active_kind)
	{
		chiaki_controller_state_set_idle(&out);
		menu_combo_pressed = false;
		active_kind = PadKind::None;

		const long long now = NowMs();
		if (sony.handle == INVALID_HANDLE_VALUE && now - last_hid_scan_ms >= 1000)
		{
			sony.OpenFirstSony(true);
			last_hid_scan_ms = now;
		}
		else if (sony.handle != INVALID_HANDLE_VALUE && now - last_hid_scan_ms >= 2000)
		{
			last_hid_scan_ms = now;
			if (sony.got_enhanced_or_usb && now - sony.last_report_ms >= 2500)
			{
				sony.Close();
				sony.OpenFirstSony(true);
			}
			else if (sony.bluetooth && sony.HasUsbCandidate())
			{
				sony.OpenFirstSony(true);
			}
		}

		const bool have_sony = sony.Poll();

		ChiakiControllerState xi_state = {};
		bool xi_combo = false;
		int xi_user = -1;
		const bool have_xi = ReadXInput(xi_state, xi_combo, xi_user, now);
		active_xinput_user = xi_user;
		UpdateActivity(have_xi, xi_state, prev_xi, has_prev_xi, xi_last_act_ms, now);

		ChiakiControllerState wgi_state = {};
		const bool have_wgi = wgi.Poll(wgi_state, now);
		UpdateActivity(have_wgi, wgi_state, prev_wgi, has_prev_wgi, wgi_last_act_ms, now);

		bool have_xbox = false;
		ChiakiControllerState xbox_state = {};
		bool xbox_combo = false;
		XboxBackend chosen_xbox_backend = XboxBackend::None;

		if (have_xi || have_wgi)
		{
			if (xbox_hid.handle != INVALID_HANDLE_VALUE) xbox_hid.Close();
			if (have_xi && have_wgi)
			{
				if (wgi_last_act_ms > xi_last_act_ms)
				{
					xbox_state = wgi_state;
					if (xi_state.buttons & CHIAKI_CONTROLLER_BUTTON_PS)
						xbox_state.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
					xbox_combo = xi_combo;
					chosen_xbox_backend = XboxBackend::Wgi;
				}
				else
				{
					xbox_state = xi_state;
					xbox_combo = xi_combo;
					chosen_xbox_backend = XboxBackend::XInput;
				}
			}
			else if (have_xi)
			{
				xbox_state = xi_state;
				xbox_combo = xi_combo;
				chosen_xbox_backend = XboxBackend::XInput;
			}
			else
			{
				xbox_state = wgi_state;
				xbox_combo = false;
				chosen_xbox_backend = XboxBackend::Wgi;
			}
			have_xbox = true;
		}
		else
		{
			if (xbox_hid.handle == INVALID_HANDLE_VALUE && now - last_xbox_hid_scan_ms >= 1500)
			{
				xbox_hid.OpenFirstXboxHid();
				last_xbox_hid_scan_ms = now;
			}
			if (xbox_hid.Poll())
			{
				have_xbox = true;
				xbox_state = xbox_hid.state;
				chosen_xbox_backend = XboxBackend::XboxHid;
				xbox_combo = ((xbox_state.buttons & (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS)) ==
							  (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS));
			}
		}

		ChiakiControllerState gen_state = {};
		const bool have_gen = ReadGenericWinMM(gen_state, have_sony, have_xbox);

		UpdateActivity(have_sony, sony.state, prev_sony, has_prev_sony, sony_act_ms, now);
		UpdateActivity(have_xbox, xbox_state, prev_xbox, has_prev_xbox, xbox_act_ms, now);
		UpdateActivity(have_gen, gen_state, prev_gen, has_prev_gen, gen_act_ms, now);

		PadKind pick = PadKind::None;
		long long best_ms = 0;
		if (have_sony && sony_act_ms > best_ms) { best_ms = sony_act_ms; pick = sony.kind; }
		if (have_xbox && xbox_act_ms > best_ms) { best_ms = xbox_act_ms; pick = PadKind::XInput; }
		if (have_gen && gen_act_ms > best_ms)   { best_ms = gen_act_ms; pick = PadKind::Generic; }

		if (pick != PadKind::None)
		{
			last_active_kind = pick;
		}
		else
		{
			const bool last_ok =
				(have_sony && last_active_kind == sony.kind) ||
				(have_xbox && last_active_kind == PadKind::XInput) ||
				(have_gen && last_active_kind == PadKind::Generic);
			if (last_ok) pick = last_active_kind;
			else if (have_sony) pick = sony.kind;
			else if (have_xbox) pick = PadKind::XInput;
			else if (have_gen) pick = PadKind::Generic;
		}

		bool combo_now = false;
		if (have_sony && pick == sony.kind)
		{
			out = sony.state;
			active_kind = sony.kind;
			active_xbox_backend = XboxBackend::None;
			combo_now = ((sony.state.buttons & (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS)) ==
						 (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS));
		}
		else if (have_xbox && pick == PadKind::XInput)
		{
			out = xbox_state;
			active_kind = PadKind::XInput;
			active_xbox_backend = chosen_xbox_backend;
			combo_now = xbox_combo;
		}
		else if (have_gen && pick == PadKind::Generic)
		{
			out = gen_state;
			active_kind = PadKind::Generic;
			active_xbox_backend = XboxBackend::None;
			combo_now = ((gen_state.buttons & (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS)) ==
						 (CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_OPTIONS));
		}
		else
		{
			active_xbox_backend = XboxBackend::None;
		}

		if (combo_now && !was_menu_combo) menu_combo_pressed = true;
		was_menu_combo = combo_now;

		// Flush pending rumble / LED / adaptive trigger updates cleanly (rate-limited to <= 60 Hz).
		PadOutputState snap;
		bool send_now = false;
		{
			std::lock_guard<std::mutex> hold(out_lock);
			if (out_dirty && now - last_output_sent_ms >= 16)
			{
				snap = out_state;
				out_dirty = false;
				last_output_sent_ms = now;
				send_now = true;
			}
		}
		if (send_now)
		{
			if (sony.handle != INVALID_HANDLE_VALUE)
				sony.SendOutput(pick == sony.kind ? snap : PadOutputState{});
			const bool xbox_selected = (pick == PadKind::XInput);
			const PadOutputState xi_out = (xbox_selected && active_xbox_backend == XboxBackend::XInput) ? snap : PadOutputState{};
			const PadOutputState wgi_out = (xbox_selected && active_xbox_backend == XboxBackend::Wgi) ? snap : PadOutputState{};
			const PadOutputState hid_out = (xbox_selected && active_xbox_backend == XboxBackend::XboxHid) ? snap : PadOutputState{};

			if (active_xinput_user >= 0)
			{
				XINPUT_VIBRATION v = { static_cast<WORD>(xi_out.rumble_left * 257), static_cast<WORD>(xi_out.rumble_right * 257) };
				XInputSetState(static_cast<DWORD>(active_xinput_user), &v);
			}
			if (have_wgi)
				wgi.SetVibration(wgi_out.rumble_left, wgi_out.rumble_right);
			if (xbox_hid.handle != INVALID_HANDLE_VALUE)
				xbox_hid.SendRumble(hid_out.rumble_left, hid_out.rumble_right);
		}

		return active_kind != PadKind::None;
	}
};

PadManager g_pad;

} // namespace

void PadInit() { g_pad.Init(); }
void PadShutdown() { g_pad.Shutdown(); }

bool PadHasDualSense()
{
	GUID hid_guid = {};
	HidD_GetHidGuid(&hid_guid);
	HDEVINFO devs = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (devs == INVALID_HANDLE_VALUE) return false;
	bool found = false;
	SP_DEVICE_INTERFACE_DATA did = {};
	did.cbSize = sizeof(did);
	for (DWORD idx = 0; !found && SetupDiEnumDeviceInterfaces(devs, nullptr, &hid_guid, idx, &did); ++idx)
	{
		DWORD needed = 0;
		SetupDiGetDeviceInterfaceDetailW(devs, &did, nullptr, 0, &needed, nullptr);
		if (needed == 0) continue;
		std::vector<uint8_t> detail_buf(needed);
		auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(detail_buf.data());
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, detail, needed, nullptr, nullptr)) continue;
		HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (h == INVALID_HANDLE_VALUE) continue;
		HIDD_ATTRIBUTES attr = {};
		attr.Size = sizeof(attr);
		if (HidD_GetAttributes(h, &attr) && attr.VendorID == kSonyVid && (attr.ProductID == kPidDualSense || attr.ProductID == kPidDualSenseEdge))
			found = true;
		CloseHandle(h);
	}
	SetupDiDestroyDeviceInfoList(devs);
	return found;
}

bool PadPoll(ChiakiControllerState &out, bool &menu_combo_pressed, PadKind &active_kind)
{
	return g_pad.Poll(out, menu_combo_pressed, active_kind);
}

void PadSetRumble(uint8_t left, uint8_t right)
{
	std::lock_guard<std::mutex> hold(g_pad.out_lock);
	if (g_pad.out_state.rumble_left != left || g_pad.out_state.rumble_right != right)
	{
		g_pad.out_state.rumble_left = left;
		g_pad.out_state.rumble_right = right;
		g_pad.out_dirty = true;
	}
}

void PadSetLed(uint8_t r, uint8_t g, uint8_t b)
{
	std::lock_guard<std::mutex> hold(g_pad.out_lock);
	g_pad.out_state.has_led = true;
	g_pad.out_state.led_r = r;
	g_pad.out_state.led_g = g;
	g_pad.out_state.led_b = b;
	g_pad.out_dirty = true;
}

void PadSetTriggerEffects(uint8_t type_left, const uint8_t left[10], uint8_t type_right, const uint8_t right[10])
{
	std::lock_guard<std::mutex> hold(g_pad.out_lock);
	g_pad.out_state.has_triggers = true;
	g_pad.out_state.trig_left_type = type_left;
	g_pad.out_state.trig_right_type = type_right;
	if (left) memcpy(g_pad.out_state.trig_left, left, 10);
	if (right) memcpy(g_pad.out_state.trig_right, right, 10);
	g_pad.out_dirty = true;
}

int PadSelfTest()
{
	auto fail = [](const char *msg) -> int {
		std::printf("PAD_SELF_TEST_FAIL: %s\n", msg);
		return 1;
	};

	// 1. Axis conversion checks
	if (AxisFromByte(0) != -32767 || AxisFromByte(128) != 0 || AxisFromByte(255) != 32767)
		return fail("AxisFromByte endpoints mismatch");

	// 2. DualSense USB (0x01, 64 bytes)
	{
		TouchTracker tt;
		ChiakiControllerState s{};
		uint8_t r[64] = {};
		r[0] = 0x01;
		r[1] = 255; r[2] = 0; // LX=+32767, LY=-32767
		r[3] = 128; r[4] = 255; // RX=0, RY=+32767
		r[5] = 200; r[6] = 150; // L2, R2
		r[8] = 0x20 | 0x02; // Cross + D-pad RIGHT
		r[9] = 0x20 | 0x01; // Options + L1
		r[10] = 0x01 | 0x02; // PS + Touchpad click
		// Finger 0 active at (1000, 500): p1 = 0xE8, p2 = 0x43, p3 = 0x1F (x=0x3E8=1000, y=0x1F4=500)
		r[33] = 0x01; r[34] = 0xE8; r[35] = 0x43; r[36] = 0x1F;
		r[37] = 0x80; // Finger 1 inactive
		if (!ParseDualSenseReport(r, sizeof(r), tt, s)) return fail("DualSense USB parse failed");
		if (s.left_x != 32767 || s.left_y != -32767 || s.right_x != 0 || s.right_y != 32767)
			return fail("DualSense USB axes mismatch");
		if (s.l2_state != 200 || s.r2_state != 150) return fail("DualSense USB triggers mismatch");
		const uint32_t exp_btns = CHIAKI_CONTROLLER_BUTTON_CROSS | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT |
			CHIAKI_CONTROLLER_BUTTON_OPTIONS | CHIAKI_CONTROLLER_BUTTON_L1 |
			CHIAKI_CONTROLLER_BUTTON_PS | CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
		if (s.buttons != exp_btns) return fail("DualSense USB buttons mismatch");
		if (s.touches[0].id < 0 || s.touches[0].x != 1000 || s.touches[0].y != 500)
			return fail("DualSense USB touch start failed");
		// Release touch
		r[33] = 0x81;
		if (!ParseDualSenseReport(r, sizeof(r), tt, s) || s.touches[0].id != -1)
			return fail("DualSense USB touch stop failed");
	}

	// 3. DualSense BT enhanced (0x31, 78 bytes) & basic (0x01, 10 bytes)
	{
		TouchTracker tt;
		ChiakiControllerState s{};
		uint8_t bt[78] = {};
		bt[0] = 0x31; bt[2] = 0; bt[3] = 255; bt[6] = 99; bt[7] = 88;
		bt[9] = 0x80 | 0x00; // Pyramid + D-pad UP
		bt[10] = 0x02 | 0x10; // R1 + Share
		if (!ParseDualSenseReport(bt, sizeof(bt), tt, s)) return fail("DualSense BT 0x31 parse failed");
		if (s.left_x != -32767 || s.left_y != 32767 || s.l2_state != 99 || s.r2_state != 88)
			return fail("DualSense BT 0x31 values mismatch");
		if (!(s.buttons & CHIAKI_CONTROLLER_BUTTON_PYRAMID) || !(s.buttons & CHIAKI_CONTROLLER_BUTTON_SHARE))
			return fail("DualSense BT 0x31 buttons mismatch");

		uint8_t basic[10] = {};
		basic[0] = 0x01; basic[1] = 255; basic[5] = 0x40 | 0x08; basic[8] = 255;
		if (!ParseDualSenseReport(basic, sizeof(basic), tt, s)) return fail("DualSense BT basic parse failed");
		if (s.left_x != 32767 || !(s.buttons & CHIAKI_CONTROLLER_BUTTON_MOON) || s.l2_state != 255)
			return fail("DualSense BT basic values mismatch");
	}

	// 4. DualShock 4 USB (0x01, 64 bytes) & BT (0x11, 78 bytes)
	{
		TouchTracker tt;
		ChiakiControllerState s{};
		uint8_t usb[64] = {};
		usb[0] = 0x01; usb[5] = 0x10 | 0x04; usb[6] = 0x04 | 0x08; // Box + D-pad DOWN + digital L2/R2
		usb[8] = 0; usb[9] = 123;
		if (!ParseDualShock4Report(usb, sizeof(usb), tt, s)) return fail("DS4 USB parse failed");
		if (!(s.buttons & CHIAKI_CONTROLLER_BUTTON_BOX) || !(s.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN) || s.l2_state != 255 || s.r2_state != 123)
			return fail("DS4 USB values mismatch");

		uint8_t bt[78] = {};
		bt[0] = 0x11; bt[7] = 0x20 | 0x06; bt[8] = 0x40 | 0x80; bt[10] = 55; bt[11] = 66;
		if (!ParseDualShock4Report(bt, sizeof(bt), tt, s)) return fail("DS4 BT 0x11 parse failed");
		if (!(s.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS) || !(s.buttons & CHIAKI_CONTROLLER_BUTTON_L3) || s.l2_state != 55 || s.r2_state != 66)
			return fail("DS4 BT 0x11 values mismatch");
	}

	// 5. USB & BT output packets + CRC-32 validation
	{
		PadOutputState st;
		st.rumble_left = 180;
		st.rumble_right = 90;
		st.has_led = true;
		st.led_r = 10; st.led_g = 20; st.led_b = 200;
		st.has_triggers = true;
		st.trig_left_type = 0x02;
		st.trig_right_type = 0x01;

		uint8_t ds_usb[48] = {};
		if (BuildDualSenseOutputReport(false, st, ds_usb, sizeof(ds_usb)) != 48) return fail("DualSense USB out len");
		if (ds_usb[0] != 0x02 || ds_usb[1] != 0x0F || ds_usb[2] != 0x04 || ds_usb[3] != 90 || ds_usb[4] != 180 || ds_usb[45] != 10)
			return fail("DualSense USB out payload");

		uint8_t ds_bt[78] = {};
		if (BuildDualSenseOutputReport(true, st, ds_bt, sizeof(ds_bt)) != 78) return fail("DualSense BT out len");
		const uint32_t expected_ds_crc = SonyBtCrc32(ds_bt, 74);
		const uint32_t got_ds_crc = static_cast<uint32_t>(ds_bt[74]) | (static_cast<uint32_t>(ds_bt[75]) << 8) |
			(static_cast<uint32_t>(ds_bt[76]) << 16) | (static_cast<uint32_t>(ds_bt[77]) << 24);
		if (expected_ds_crc != got_ds_crc || ds_bt[0] != 0x31 || ds_bt[1] != 0x02 || ds_bt[4] != 90 || ds_bt[5] != 180)
			return fail("DualSense BT out CRC/payload");

		uint8_t ds4_bt[78] = {};
		if (BuildDualShock4OutputReport(true, st, ds4_bt, sizeof(ds4_bt)) != 78) return fail("DS4 BT out len");
		const uint32_t expected_ds4_crc = SonyBtCrc32(ds4_bt, 74);
		const uint32_t got_ds4_crc = static_cast<uint32_t>(ds4_bt[74]) | (static_cast<uint32_t>(ds4_bt[75]) << 8) |
			(static_cast<uint32_t>(ds4_bt[76]) << 16) | (static_cast<uint32_t>(ds4_bt[77]) << 24);
		if (expected_ds4_crc != got_ds4_crc || ds4_bt[0] != 0x11 || ds4_bt[6] != 90 || ds4_bt[7] != 180)
			return fail("DS4 BT out CRC/payload");
	}

	// 6. Virtual vJoy filter & DualSense USB-over-BT ranking checks
	if (!IsVirtualJoystick(0x1234, 0xBEAD, L"vJoy Device")) return fail("IsVirtualJoystick vJoy VID/PID check");
	if (!IsVirtualJoystick(0x9999, 0x0001, L"vJoy Virtual Joystick")) return fail("IsVirtualJoystick vJoy name check");
	if (IsVirtualJoystick(0x054C, 0x0CE6, L"Wireless Controller")) return fail("IsVirtualJoystick DualSense false positive");
	{
		SonyCandidate ds_usb{ L"usb", PadKind::DualSense, false, 64, 48 };
		SonyCandidate ds_bt{ L"bt", PadKind::DualSense, true, 78, 78 };
		SonyCandidate ds4_usb{ L"ds4u", PadKind::DualShock4, false, 64, 32 };
		if (!(ScoreSonyCandidate(ds_usb, true) > ScoreSonyCandidate(ds_bt, true) &&
			  ScoreSonyCandidate(ds_bt, true) > ScoreSonyCandidate(ds4_usb, true)))
			return fail("Sony candidate preference ranking mismatch");
	}

	// 7. Windows.Gaming.Input reading conversion (including WGI Y-axis negation)
	{
		using namespace ABI::Windows::Gaming::Input;
		GamepadReading wr{};
		wr.Buttons = static_cast<GamepadButtons>(GamepadButtons_A | GamepadButtons_Y | GamepadButtons_Menu | GamepadButtons_View | GamepadButtons_DPadLeft);
		wr.LeftTrigger = 0.5;
		wr.RightTrigger = 1.0;
		wr.LeftThumbstickX = 1.0;
		wr.LeftThumbstickY = 1.0;   // UP -> -32767
		wr.RightThumbstickX = -0.5;
		wr.RightThumbstickY = -1.0; // DOWN -> +32767
		ChiakiControllerState ws{};
		WgiReader::ConvertWgiReading(wr, ws);
		if (ws.left_x != 32767 || ws.left_y != -32767 || ws.right_y != 32767)
			return fail("WGI stick axes mismatch");
		if (ws.l2_state != 128 || ws.r2_state != 255)
			return fail("WGI trigger scaling mismatch");
		const uint32_t exp_w = CHIAKI_CONTROLLER_BUTTON_CROSS | CHIAKI_CONTROLLER_BUTTON_PYRAMID |
			CHIAKI_CONTROLLER_BUTTON_OPTIONS | CHIAKI_CONTROLLER_BUTTON_TOUCHPAD | CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT;
		if (ws.buttons != exp_w) return fail("WGI buttons mismatch");
	}

	// 8. WinMM Microsoft Xbox (VID 0x045E) layout conversion
	{
		JOYCAPSW xc{};
		xc.wMid = kMicrosoftVid;
		xc.wCaps = JOYCAPS_HASZ | JOYCAPS_HASR | JOYCAPS_HASU | JOYCAPS_HASPOV;
		xc.wXmin = xc.wYmin = xc.wZmin = xc.wRmin = xc.wUmin = 0;
		xc.wXmax = xc.wYmax = xc.wZmax = xc.wRmax = xc.wUmax = 65535;
		JOYINFOEX ji{};
		ji.dwXpos = 32767; ji.dwYpos = 32767;
		ji.dwUpos = 65535; ji.dwRpos = 0; // Right stick: right & up
		ji.dwZpos = 65535; // Combined Z > 0 -> Left Trigger full
		ji.dwPOV = JOY_POVCENTERED;
		ji.dwButtons = (1u << 0) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9); // A + View + Menu + L3 + R3
		ChiakiControllerState xs{};
		PadManager::ConvertWinMMState(ji, xc, xs);
		if (xs.right_x != 32767 || xs.right_y != -32767 || xs.l2_state != 255 || xs.r2_state != 0)
			return fail("Xbox WinMM axes/triggers mismatch");
		const uint32_t exp_x = CHIAKI_CONTROLLER_BUTTON_CROSS | CHIAKI_CONTROLLER_BUTTON_TOUCHPAD |
			CHIAKI_CONTROLLER_BUTTON_OPTIONS | CHIAKI_CONTROLLER_BUTTON_L3 | CHIAKI_CONTROLLER_BUTTON_R3;
		if (xs.buttons != exp_x) return fail("Xbox WinMM buttons mismatch");
	}

	// 8b. XInput full-down stick (-32768) must stay DOWN (+32767), never wrap to UP (issue #116)
	{
		XINPUT_GAMEPAD xp{};
		xp.sThumbLY = -32768; xp.sThumbRY = 32767;
		ChiakiControllerState xs{};
		bool combo = false;
		PadManager::ConvertXInputGamepad(xp, xs, combo);
		if (xs.left_y != 32767 || xs.right_y != -32767)
			return fail("XInput full-down stick wrapped");
	}

	// 8c. A non-Microsoft XInput pad seen through WinMM (MSI Claw: VID 0x0DB0) keeps the XInput layout (issue #121)
	{
		JOYCAPSW cc{};
		cc.wMid = 0x0DB0;
		cc.wNumButtons = 10;
		cc.wCaps = JOYCAPS_HASZ | JOYCAPS_HASR | JOYCAPS_HASU | JOYCAPS_HASPOV;
		cc.wXmin = cc.wYmin = cc.wZmin = cc.wRmin = cc.wUmin = 0;
		cc.wXmax = cc.wYmax = cc.wZmax = cc.wRmax = cc.wUmax = 65535;
		JOYINFOEX ji{};
		ji.dwXpos = ji.dwYpos = ji.dwZpos = 32767;
		ji.dwUpos = 65535; ji.dwRpos = 32767;
		ji.dwPOV = JOY_POVCENTERED;
		ji.dwButtons = (1u << 8) | (1u << 9); // L3 + R3
		ChiakiControllerState cs{};
		PadManager::ConvertWinMMState(ji, cc, cs);
		if (cs.buttons != (CHIAKI_CONTROLLER_BUTTON_L3 | CHIAKI_CONTROLLER_BUTTON_R3) || cs.right_x != 32767)
			return fail("XInput-layout WinMM pad mapping mismatch");
	}

	// 9. Delta-based multi-controller arbitration (constant stick drift vs real input)
	{
		ChiakiControllerState a{}, b{};
		chiaki_controller_state_set_idle(&a);
		chiaki_controller_state_set_idle(&b);
		a.left_x = 6200; b.left_x = 6400; // small jitter within delta threshold
		if (StateChangedSignificantly(a, b)) return fail("StateChangedSignificantly false positive on minor drift");
		b.left_x = 12000;
		if (!StateChangedSignificantly(a, b)) return fail("StateChangedSignificantly missed stick move");
		b = a; b.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
		if (!StateChangedSignificantly(a, b)) return fail("StateChangedSignificantly missed button press");
	}

	// 10. Live system controller probe (non-failing if no controller plugged into CI/dev machine)
	PadInit();
	ChiakiControllerState live_s{};
	bool combo = false;
	PadKind kind = PadKind::None;
	const bool live_ok = PadPoll(live_s, combo, kind);
	const bool has_ds = PadHasDualSense();
	PadShutdown();

	std::printf("PAD_SELF_TEST_PASS (hasDualSense=%s liveConnected=%s kind=%d)\n",
		has_ds ? "true" : "false", live_ok ? "true" : "false", static_cast<int>(kind));
	return 0;
}

int PadBridgeRun()
{
	PadInit();
	std::atomic<bool> stop{ false };
	std::thread stdin_thread([&stop]() {
		char line[256];
		while (!stop.load() && std::fgets(line, sizeof(line), stdin))
		{
			if (std::strncmp(line, "quit", 4) == 0)
			{
				stop = true;
				break;
			}
			int l = 0, r = 0;
			if (sscanf_s(line, "rumble %d %d", &l, &r) == 2)
			{
				PadSetRumble(static_cast<uint8_t>(std::clamp(l, 0, 255)), static_cast<uint8_t>(std::clamp(r, 0, 255)));
			}
		}
		stop = true;
	});

	bool prev_init = false;
	bool prev_conn = false;
	PadKind prev_kind = PadKind::None;
	unsigned prev_mask = 0;
	unsigned prev_lt = 0, prev_rt = 0;
	int prev_lx = 0, prev_ly = 0, prev_rx = 0, prev_ry = 0;
	long long last_sent_ms = 0;

	while (!stop.load())
	{
		ChiakiControllerState st{};
		bool menu_combo = false;
		PadKind kind = PadKind::None;
		const bool connected = PadPoll(st, menu_combo, kind);

		unsigned mask = 0;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_CROSS) mask |= 0x0001u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_MOON) mask |= 0x0002u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_BOX) mask |= 0x0004u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_PYRAMID) mask |= 0x0008u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_L1) mask |= 0x0010u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_R1) mask |= 0x0020u;
		if (st.buttons & (CHIAKI_CONTROLLER_BUTTON_SHARE | CHIAKI_CONTROLLER_BUTTON_TOUCHPAD)) mask |= 0x0040u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_OPTIONS) mask |= 0x0080u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_L3) mask |= 0x0100u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_R3) mask |= 0x0200u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_UP) mask |= 0x0400u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN) mask |= 0x0800u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT) mask |= 0x1000u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT) mask |= 0x2000u;
		if (st.buttons & CHIAKI_CONTROLLER_BUTTON_PS) mask |= 0x4000u;

		// Suppress Nexus + Menu while PS+Options / Guide+Start combo is held so opening MFG SUPER MOTION menu
		// does not simultaneously open Xbox Guide or pause the game.
		if ((mask & (0x4000u | 0x0080u)) == (0x4000u | 0x0080u))
			mask &= ~(0x4000u | 0x0080u);

		if (menu_combo) Say("@menu");

		const unsigned lt = st.l2_state;
		const unsigned rt = st.r2_state;
		const int lx = st.left_x;
		const int ly = st.left_y;
		const int rx = st.right_x;
		const int ry = st.right_y;
		const long long now = NowMs();

		const bool changed = !prev_init || connected != prev_conn || kind != prev_kind || mask != prev_mask ||
			lt != prev_lt || rt != prev_rt || lx != prev_lx || ly != prev_ly || rx != prev_rx || ry != prev_ry;
		if (changed || (now - last_sent_ms >= 100))
		{
			Say("@pad %d %d %u %u %u %d %d %d %d",
				connected ? 1 : 0, static_cast<int>(kind), mask, lt, rt, lx, ly, rx, ry);
			prev_init = true;
			prev_conn = connected;
			prev_kind = kind;
			prev_mask = mask;
			prev_lt = lt;
			prev_rt = rt;
			prev_lx = lx;
			prev_ly = ly;
			prev_rx = rx;
			prev_ry = ry;
			last_sent_ms = now;
		}
		Sleep(8);
	}

	if (stdin_thread.joinable()) stdin_thread.join();
	PadShutdown();
	return 0;
}
