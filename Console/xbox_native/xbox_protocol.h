// xbox_protocol.h - Pure protocol serialization, SDP/ICE formatting, RTP header parsing,
// Annex-B H.264 NALU inspection, and Xbox input/rumble binary codecs for mfgsm-xbox.exe.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
#include <chiaki/controller.h>
}

namespace xbox_proto {

// ---- RFC 4648 Base64 encode/decode for single-line stdin/stdout transport ----

inline std::string Base64Encode(const uint8_t *data, size_t len)
{
	static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve(((len + 2) / 3) * 4);
	for (size_t i = 0; i < len; i += 3)
	{
		const uint32_t b0 = data[i];
		const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
		const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
		const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
		out.push_back(kTable[(v >> 18) & 0x3F]);
		out.push_back(kTable[(v >> 12) & 0x3F]);
		out.push_back((i + 1 < len) ? kTable[(v >> 6) & 0x3F] : '=');
		out.push_back((i + 2 < len) ? kTable[v & 0x3F] : '=');
	}
	return out;
}

inline std::string Base64Encode(const std::string &s)
{
	return Base64Encode(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

inline bool Base64Decode(const std::string &in, std::vector<uint8_t> &out)
{
	out.clear();
	auto val = [](unsigned char c) -> int {
		if (c >= 'A' && c <= 'Z') return c - 'A';
		if (c >= 'a' && c <= 'z') return c - 'a' + 26;
		if (c >= '0' && c <= '9') return c - '0' + 52;
		if (c == '+') return 62;
		if (c == '/') return 63;
		return -1;
	};
	uint32_t buf = 0;
	int bits = 0;
	bool saw_pad = false;
	for (unsigned char c : in)
	{
		if (std::isspace(c)) continue;
		if (c == '=')
		{
			saw_pad = true;
			continue;
		}
		if (saw_pad) return false;
		const int v = val(c);
		if (v < 0) return false;
		buf = (buf << 6) | static_cast<uint32_t>(v);
		bits += 6;
		if (bits >= 8)
		{
			bits -= 8;
			out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFFu));
		}
	}
	return true;
}

inline bool Base64DecodeString(const std::string &in, std::string &out)
{
	std::vector<uint8_t> bytes;
	if (!Base64Decode(in, bytes)) return false;
	out.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
	return true;
}

// ---- SDP preparation (CRLF normalization + explicit b=AS:<kbps> on m=video) ----

inline std::string PrepareOfferSdp(const std::string &rawSdp, int kbps)
{
	std::vector<std::string> lines;
	std::string cur;
	for (size_t i = 0; i < rawSdp.size(); ++i)
	{
		char c = rawSdp[i];
		if (c == '\r') continue;
		if (c == '\n')
		{
			if (!cur.empty()) lines.push_back(std::move(cur));
			cur.clear();
		}
		else
		{
			cur.push_back(c);
		}
	}
	if (!cur.empty()) lines.push_back(std::move(cur));

	std::vector<std::string> filtered;
	filtered.reserve(lines.size() + 2);
	bool inVideo = false;
	for (const std::string &line : lines)
	{
		if (line.rfind("m=", 0) == 0)
			inVideo = (line.rfind("m=video", 0) == 0);
		if (inVideo && (line.rfind("b=AS:", 0) == 0 || line.rfind("b=TIAS:", 0) == 0))
			continue;
		filtered.push_back(line);
	}

	if (kbps > 0)
	{
		for (size_t i = 0; i < filtered.size(); ++i)
		{
			if (filtered[i].rfind("m=video", 0) == 0)
			{
				size_t ins = i + 1;
				while (ins < filtered.size() && (filtered[ins].rfind("i=", 0) == 0 || filtered[ins].rfind("c=", 0) == 0))
					++ins;
				filtered.insert(filtered.begin() + ins, "b=AS:" + std::to_string(kbps));
				break;
			}
		}
	}

	std::string out;
	for (const std::string &line : filtered)
	{
		out += line;
		out += "\r\n";
	}
	return out;
}

// ---- Little-endian serialization helpers ----

inline void WriteLe16(uint8_t *dst, uint16_t v)
{
	dst[0] = static_cast<uint8_t>(v & 0xFFu);
	dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void WriteLe16Signed(uint8_t *dst, int16_t v)
{
	WriteLe16(dst, static_cast<uint16_t>(v));
}

inline void WriteLe32(uint8_t *dst, uint32_t v)
{
	dst[0] = static_cast<uint8_t>(v & 0xFFu);
	dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
	dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
	dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void WriteLe64Double(uint8_t *dst, double v)
{
	uint64_t bits = 0;
	static_assert(sizeof(double) == sizeof(uint64_t));
	std::memcpy(&bits, &v, sizeof(bits));
	for (int i = 0; i < 8; ++i)
		dst[i] = static_cast<uint8_t>((bits >> (8 * i)) & 0xFFu);
}

inline uint16_t ReadLe16(const uint8_t *src)
{
	return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
}

inline uint16_t ReadBe16(const uint8_t *src)
{
	return (static_cast<uint16_t>(src[0]) << 8) | static_cast<uint16_t>(src[1]);
}

inline uint32_t ReadBe32(const uint8_t *src)
{
	return (static_cast<uint32_t>(src[0]) << 24) |
	       (static_cast<uint32_t>(src[1]) << 16) |
	       (static_cast<uint32_t>(src[2]) << 8) |
	       static_cast<uint32_t>(src[3]);
}

// ---- Xbox Binary InputChannel Protocol (matches xCloudPlayer Input/Packet.ts byte-for-byte) ----

inline constexpr uint16_t kReportMetadata = 1;
inline constexpr uint16_t kReportGamepad = 2;
inline constexpr uint16_t kReportClientMetadata = 8;
inline constexpr uint16_t kReportServerMetadata = 16;
inline constexpr uint16_t kReportVibration = 128;

struct FrameMetadataRecord
{
	uint32_t serverDataKey = 0; // RTP timestamp of rendered video frame
	uint32_t arrivalMs = 0;
	uint32_t submittedMs = 0;
	uint32_t decodedMs = 0;
	uint32_t renderedMs = 0;
};

inline std::vector<uint8_t> BuildClientMetadataPacket(uint32_t seq, double timeMs, uint8_t maxTouchpoints = 2)
{
	std::vector<uint8_t> pkt(15, 0);
	WriteLe16(pkt.data() + 0, kReportClientMetadata);
	WriteLe32(pkt.data() + 2, seq);
	WriteLe64Double(pkt.data() + 6, timeMs);
	pkt[14] = maxTouchpoints;
	return pkt;
}

inline int16_t ClampXboxAxis(int v)
{
	return static_cast<int16_t>(std::clamp(v, -32767, 32767));
}

inline uint16_t ScaleXboxTrigger(uint8_t v255)
{
	return static_cast<uint16_t>((static_cast<uint32_t>(v255) * 65535u + 127u) / 255u);
}

inline std::vector<uint8_t> BuildInputReportPacket(
	uint32_t seq,
	double timeMs,
	const std::vector<FrameMetadataRecord> &meta,
	const ChiakiControllerState *pad,
	bool suppressMenuCombo)
{
	const size_t metaCount = std::min<size_t>(meta.size(), 29);
	const uint16_t reportType =
		(metaCount > 0 ? kReportMetadata : 0) |
		(pad != nullptr ? kReportGamepad : 0);
	if (reportType == 0)
		return {};

	const size_t totalSize =
		14 +
		(metaCount > 0 ? 1 + 28 * metaCount : 0) +
		(pad != nullptr ? 24 : 0);

	std::vector<uint8_t> pkt(totalSize, 0);
	WriteLe16(pkt.data() + 0, reportType);
	WriteLe32(pkt.data() + 2, seq);
	WriteLe64Double(pkt.data() + 6, timeMs);

	size_t off = 14;
	if (metaCount > 0)
	{
		pkt[off++] = static_cast<uint8_t>(metaCount);
		const uint32_t nowU32 = static_cast<uint32_t>(std::max(0.0, timeMs));
		for (size_t i = 0; i < metaCount; ++i)
		{
			const FrameMetadataRecord &m = meta[i];
			WriteLe32(pkt.data() + off + 0, m.serverDataKey);
			WriteLe32(pkt.data() + off + 4, m.arrivalMs);
			WriteLe32(pkt.data() + off + 8, m.submittedMs);
			WriteLe32(pkt.data() + off + 12, m.decodedMs);
			WriteLe32(pkt.data() + off + 16, m.renderedMs);
			WriteLe32(pkt.data() + off + 20, nowU32);
			WriteLe32(pkt.data() + off + 24, nowU32);
			off += 28;
		}
	}

	if (pad != nullptr)
	{
		pkt[off++] = 1; // gamepadFrames.length
		pkt[off++] = 0; // GamepadIndex

		uint16_t buttonMask = 0;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_PS)         buttonMask |= 0x0002u; // Nexus
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_OPTIONS)    buttonMask |= 0x0004u; // Menu
		if (pad->buttons & (CHIAKI_CONTROLLER_BUTTON_SHARE | CHIAKI_CONTROLLER_BUTTON_TOUCHPAD))
			buttonMask |= 0x0008u; // View
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_CROSS)      buttonMask |= 0x0010u; // A
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_MOON)       buttonMask |= 0x0020u; // B
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_BOX)        buttonMask |= 0x0040u; // X
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_PYRAMID)    buttonMask |= 0x0080u; // Y
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_UP)    buttonMask |= 0x0100u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN)  buttonMask |= 0x0200u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT)  buttonMask |= 0x0400u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT) buttonMask |= 0x0800u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_L1)         buttonMask |= 0x1000u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_R1)         buttonMask |= 0x2000u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_L3)         buttonMask |= 0x4000u;
		if (pad->buttons & CHIAKI_CONTROLLER_BUTTON_R3)         buttonMask |= 0x8000u;

		if (suppressMenuCombo && (buttonMask & 0x0006u) == 0x0006u)
			buttonMask &= ~0x0006u;

		WriteLe16(pkt.data() + off + 0, buttonMask);
		WriteLe16Signed(pkt.data() + off + 2, ClampXboxAxis(pad->left_x));
		WriteLe16Signed(pkt.data() + off + 4, ClampXboxAxis(-static_cast<int>(pad->left_y)));
		WriteLe16Signed(pkt.data() + off + 6, ClampXboxAxis(pad->right_x));
		WriteLe16Signed(pkt.data() + off + 8, ClampXboxAxis(-static_cast<int>(pad->right_y)));
		WriteLe16(pkt.data() + off + 10, ScaleXboxTrigger(pad->l2_state));
		WriteLe16(pkt.data() + off + 12, ScaleXboxTrigger(pad->r2_state));
		// [off+14..off+17] PhysicalPhysicality = 0, [off+18..off+21] VirtualPhysicality = 0
	}
	return pkt;
}

inline std::vector<uint8_t> BuildGamepadPacket(uint32_t seq, double timeMs, const ChiakiControllerState &st, bool suppressMenuCombo)
{
	return BuildInputReportPacket(seq, timeMs, {}, &st, suppressMenuCombo);
}

inline bool ParseVibrationReport(const uint8_t *data, size_t len, uint8_t &strong255, uint8_t &weak255, uint16_t &durationMs)
{
	if (!data || len < 13) return false;
	const uint16_t reportType = ReadLe16(data);
	size_t off = 2;
	if (reportType & kReportServerMetadata) off += 8;
	if ((reportType & kReportVibration) == 0 || len < off + 11) return false;

	const double strong = std::clamp(static_cast<double>(data[off + 2]) / 100.0, 0.0, 1.0);
	const double weak = std::clamp(static_cast<double>(data[off + 3]) / 100.0, 0.0, 1.0);
	const double lt = std::clamp(static_cast<double>(data[off + 4]) / 100.0, 0.0, 1.0);
	const double rt = std::clamp(static_cast<double>(data[off + 5]) / 100.0, 0.0, 1.0);
	const double weakMerged = std::min(1.0, weak + (lt + rt) * 0.25);

	strong255 = static_cast<uint8_t>(std::lround(strong * 255.0));
	weak255 = static_cast<uint8_t>(std::lround(weakMerged * 255.0));
	durationMs = ReadLe16(data + off + 6);
	return true;
}

// ---- RFC 3550 RTP parser for Opus audio packets ----

struct ParsedRtp
{
	uint8_t payloadType = 0;
	uint16_t seq = 0;
	uint32_t timestamp = 0;
	const uint8_t *payload = nullptr;
	size_t payloadLen = 0;
};

inline bool ParseRtpPacket(const uint8_t *data, size_t len, ParsedRtp &out)
{
	if (!data || len < 12) return false;
	const uint8_t v = (data[0] >> 6) & 0x03u;
	if (v != 2) return false;
	// Reject RTCP packets (RFC 5761: PT byte without masking is 200..204, or masked 72..76 with SR/RR)
	const uint8_t rawSecond = data[1];
	if (rawSecond >= 192 && rawSecond <= 207) return false;

	const bool hasPadding = (data[0] & 0x20u) != 0;
	const bool hasExt = (data[0] & 0x10u) != 0;
	const size_t csrcCount = data[0] & 0x0Fu;

	size_t off = 12 + csrcCount * 4;
	if (len < off) return false;

	if (hasExt)
	{
		if (len < off + 4) return false;
		const uint16_t extWords = ReadBe16(data + off + 2);
		off += 4 + static_cast<size_t>(extWords) * 4;
		if (len < off) return false;
	}

	size_t end = len;
	if (hasPadding)
	{
		const uint8_t pad = data[len - 1];
		if (pad == 0 || pad > end - off) return false;
		end -= pad;
	}

	out.payloadType = rawSecond & 0x7Fu;
	out.seq = ReadBe16(data + 2);
	out.timestamp = ReadBe32(data + 4);
	out.payload = data + off;
	out.payloadLen = end - off;
	return out.payloadLen > 0;
}

// ---- Annex-B H.264 NALU inspector + SPS/PPS prepend helper ----

struct AnnexBState
{
	std::vector<uint8_t> cachedSps;
	std::vector<uint8_t> cachedPps;
	bool sawIdr = false;

	void Reset()
	{
		cachedSps.clear();
		cachedPps.clear();
		sawIdr = false;
	}

	// Prepares a depacketized H.264 frame for FFmpeg. Returns false if no keyframe has arrived yet
	// (avoids grey garbage macroblocks at stream startup).
	bool PrepareAccessUnit(const uint8_t *data, size_t len, std::vector<uint8_t> &out)
	{
		out.clear();
		if (!data || len < 5) return false;

		struct NaluSpan { size_t start; size_t end; uint8_t type; };
		std::vector<NaluSpan> nalus;

		auto findStartCode = [&](size_t from, size_t &codePos, size_t &codeLen) -> bool {
			for (size_t i = from; i + 2 < len; ++i)
			{
				if (data[i] == 0 && data[i + 1] == 0)
				{
					if (data[i + 2] == 1)
					{
						codePos = i; codeLen = 3; return true;
					}
					if (i + 3 < len && data[i + 2] == 0 && data[i + 3] == 1)
					{
						codePos = i; codeLen = 4; return true;
					}
				}
			}
			return false;
		};

		size_t pos = 0, codePos = 0, codeLen = 0;
		std::vector<std::pair<size_t, size_t>> starts;
		while (findStartCode(pos, codePos, codeLen))
		{
			starts.emplace_back(codePos, codePos + codeLen);
			pos = codePos + codeLen;
		}
		if (starts.empty()) return false;

		bool hasSps = false, hasPps = false, hasIdr = false;
		for (size_t i = 0; i < starts.size(); ++i)
		{
			const size_t naluStart = starts[i].second;
			const size_t naluEnd = (i + 1 < starts.size()) ? starts[i + 1].first : len;
			if (naluEnd <= naluStart) continue;
			const uint8_t ntype = data[naluStart] & 0x1Fu;
			nalus.push_back({ naluStart, naluEnd, ntype });
			if (ntype == 7)
			{
				hasSps = true;
				cachedSps.assign(data + naluStart, data + naluEnd);
			}
			else if (ntype == 8)
			{
				hasPps = true;
				cachedPps.assign(data + naluStart, data + naluEnd);
			}
			else if (ntype == 5)
			{
				hasIdr = true;
			}
		}

		if (hasIdr) sawIdr = true;
		if (!sawIdr) return false;

		const size_t reserveExtra = (!hasSps ? cachedSps.size() + 4 : 0) + (!hasPps ? cachedPps.size() + 4 : 0) + 64;
		out.reserve(len + reserveExtra);

		auto appendNalu = [&](const uint8_t *p, size_t n) {
			static const uint8_t sc[4] = { 0, 0, 0, 1 };
			out.insert(out.end(), sc, sc + 4);
			out.insert(out.end(), p, p + n);
		};

		if (hasIdr)
		{
			if (!hasSps && !cachedSps.empty()) appendNalu(cachedSps.data(), cachedSps.size());
			if (!hasPps && !cachedPps.empty()) appendNalu(cachedPps.data(), cachedPps.size());
		}

		for (const auto &n : nalus)
			appendNalu(data + n.start, n.end - n.start);

		return !out.empty();
	}
};

} // namespace xbox_proto
