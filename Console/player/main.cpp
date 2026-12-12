// mfgsm-console.exe - Console Link's player (2026-11-16, the owner: "Console Link - a PS5 / Xbox shown in the app, its
// resolution and the rest chosen, cable or Wi-Fi, a menu while playing for the stream's quality, FPS and the frame
// multiplier"). Built on libchiaki (chiaki-ng, AGPL-3.0: third_party\chiaki, COPYING there) for the PlayStations' Remote
// Play on the home network. The app (ARMO\ViewModels\ConsoleLink.fs) runs it and reads its lines on stdout:
//   @registered {json}   @woken   @error <words>   @log <level> <words>   (stream: @connected, @quit <reason>, @fps ...)
//
//   mfgsm-console register <host> <ps5|ps4> <psn account id, base64> <pin>
//       the PC linked with the console once: its PIN from Settings > System > Remote Play > Link Device
//   mfgsm-console wake <host> <ps5|ps4> <regist key>
//       a console in rest mode woken (the key the registration gave)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <atomic>

extern "C" {
#include <chiaki/common.h>
#include <chiaki/log.h>
#include <chiaki/regist.h>
#include <chiaki/discovery.h>
#include <chiaki/base64.h>
}

#include "player.h"
#include "pad.h"

static CRITICAL_SECTION g_out_lock;

void Say(const char *format, ...)
{
	char text[4096];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	EnterCriticalSection(&g_out_lock);
	fputs(text, stdout);
	fputc('\n', stdout);
	fflush(stdout);
	LeaveCriticalSection(&g_out_lock);
}

// libchiaki's own log, as "@log <level> <words>" (its verbose and debug levels left out unless asked).
static void LogCb(ChiakiLogLevel level, const char *msg, void *user)
{
	(void)user;
	const char *name = level == CHIAKI_LOG_ERROR ? "error" : level == CHIAKI_LOG_WARNING ? "warning" : level == CHIAKI_LOG_INFO ? "info" : "debug";
	Say("@log %s %s", name, msg);
}

void MakeLog(ChiakiLog *log)
{
	const bool verbose = getenv("MFGSM_CONSOLE_VERBOSE") != nullptr;
	chiaki_log_init(log, verbose ? CHIAKI_LOG_ALL : (CHIAKI_LOG_INFO | CHIAKI_LOG_WARNING | CHIAKI_LOG_ERROR), LogCb, nullptr);
}

static std::string Hex(const uint8_t *data, size_t size)
{
	static const char digits[] = "0123456789abcdef";
	std::string out;
	for (size_t i = 0; i < size; ++i) { out += digits[data[i] >> 4]; out += digits[data[i] & 15]; }
	return out;
}

static std::string Base64(const uint8_t *data, size_t size)
{
	std::vector<char> out(size * 2 + 8);
	if (chiaki_base64_encode(data, size, out.data(), out.size()) != CHIAKI_ERR_SUCCESS) return std::string();
	return std::string(out.data());
}

// (JSON text: what a name may hold made safe.)
static std::string Json(const char *text, size_t most)
{
	std::string out;
	for (size_t i = 0; i < most && text[i]; ++i)
	{
		const unsigned char c = static_cast<unsigned char>(text[i]);
		if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
		else if (c < 0x20) out += ' ';
		else out += static_cast<char>(c);
	}
	return out;
}

// ---- register

struct RegistWait
{
	HANDLE done;
	std::atomic<int> result{0};      // 1 linked, -1 failed, -2 canceled
	ChiakiRegisteredHost host{};
};

static void RegistCb(ChiakiRegistEvent *event, void *user)
{
	RegistWait *wait = static_cast<RegistWait *>(user);
	if (event->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && event->registered_host)
	{
		wait->host = *event->registered_host;
		wait->result = 1;
	}
	else wait->result = event->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_CANCELED ? -2 : -1;
	SetEvent(wait->done);
}

static int Register(const char *host, bool ps5, const char *account_b64, const char *pin_text)
{
	ChiakiLog log;
	MakeLog(&log);
	ChiakiRegistInfo info = {};
	info.target = ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
	info.host = host;
	info.broadcast = false;
	info.psn_online_id = nullptr;
	size_t account_size = sizeof(info.psn_account_id);
	if (chiaki_base64_decode(account_b64, strlen(account_b64), info.psn_account_id, &account_size) != CHIAKI_ERR_SUCCESS || account_size != sizeof(info.psn_account_id))
	{
		Say("@error account id: not 8 bytes in base64");
		return 2;
	}
	char *end = nullptr;
	const unsigned long pin = strtoul(pin_text, &end, 10);
	if (!end || *end || strlen(pin_text) != 8)
	{
		Say("@error pin: 8 digits");
		return 2;
	}
	info.pin = static_cast<uint32_t>(pin);
	info.console_pin = 0;
	info.holepunch_info = nullptr;
	info.rudp = nullptr;
	RegistWait wait;
	wait.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ChiakiRegist regist;
	if (chiaki_regist_start(&regist, &log, &info, RegistCb, &wait) != CHIAKI_ERR_SUCCESS)
	{
		Say("@error the link could not start");
		return 3;
	}
	// (A console that does not answer within a minute: the PIN screen has closed, or another network.)
	if (WaitForSingleObject(wait.done, 60000) != WAIT_OBJECT_0)
	{
		chiaki_regist_stop(&regist);
		WaitForSingleObject(wait.done, 5000);
	}
	chiaki_regist_fini(&regist);
	if (wait.result != 1)
	{
		Say("@error %s", wait.result == -2 ? "canceled" : "the console did not answer or did not take the PIN (wrong PIN, the PIN screen closed, another network or account)");
		return 4;
	}
	const ChiakiRegisteredHost &h = wait.host;
	Say("@registered {\"name\":\"%s\",\"target\":%d,\"regist_key\":\"%s\",\"morning\":\"%s\",\"mac\":\"%s\",\"key_type\":%u}",
	    Json(h.server_nickname, sizeof(h.server_nickname)).c_str(), static_cast<int>(h.target),
	    Hex(reinterpret_cast<const uint8_t *>(h.rp_regist_key), sizeof(h.rp_regist_key)).c_str(),
	    Base64(h.rp_key, sizeof(h.rp_key)).c_str(), Hex(h.server_mac, sizeof(h.server_mac)).c_str(), h.rp_key_type);
	return 0;
}

// The regist key as libchiaki holds it (16 bytes, ASCII hex padded with nothing), from the hex the app keeps.
bool RegistKeyFromHex(const char *hex, char out[CHIAKI_SESSION_AUTH_SIZE])
{
	memset(out, 0, CHIAKI_SESSION_AUTH_SIZE);
	const size_t len = strlen(hex);
	if (len != CHIAKI_SESSION_AUTH_SIZE * 2) return false;
	for (size_t i = 0; i < CHIAKI_SESSION_AUTH_SIZE; ++i)
	{
		unsigned value = 0;
		if (sscanf_s(hex + i * 2, "%2x", &value) != 1) return false;
		out[i] = static_cast<char>(value);
	}
	return true;
}

// ---- wake

static int Wake(const char *host, bool ps5, const char *regist_hex)
{
	ChiakiLog log;
	MakeLog(&log);
	char key[CHIAKI_SESSION_AUTH_SIZE + 1] = {};
	if (!RegistKeyFromHex(regist_hex, key))
	{
		Say("@error regist key");
		return 2;
	}
	// (As chiaki-ng: the key's ASCII hex read as a number is the credential the console's wake-up takes.)
	const uint64_t credential = static_cast<uint64_t>(strtoull(key, nullptr, 16));
	const ChiakiErrorCode err = chiaki_discovery_wakeup(&log, nullptr, host, credential, ps5);
	if (err != CHIAKI_ERR_SUCCESS)
	{
		Say("@error %s", chiaki_error_string(err));
		return 3;
	}
	Say("@woken");
	return 0;
}

int main(int argc, char **argv)
{
	InitializeCriticalSection(&g_out_lock);
	const std::string command = argc > 1 ? argv[1] : "";
	if (command == "pad-bridge") return PadBridgeRun();
	if (chiaki_lib_init() != CHIAKI_ERR_SUCCESS)
	{
		Say("@error libchiaki could not start");
		return 1;
	}
	int code = 2;
	if (command == "register" && argc == 6) code = Register(argv[2], strcmp(argv[3], "ps4") != 0, argv[4], argv[5]);
	else if (command == "wake" && argc == 5) code = Wake(argv[2], strcmp(argv[3], "ps4") != 0, argv[4]);
	else if (command == "stream") code = Stream(argc - 2, argv + 2);
	else if (command == "pad-test") code = PadSelfTest();
	else Say("@error usage: register <host> <ps5|ps4> <account id b64> <pin> | wake <host> <ps5|ps4> <regist key hex> | stream ... | pad-test | pad-bridge");
	return code;
}
