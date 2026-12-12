// aml_compat.h - round 74: what the Windows engine's Adaptive Motion Learning (Engine\sm_learn.inl) and its block count
// (Engine\sm_guard.inl, sm_wide.h) take from Windows and its C library, made of Linux's - so the Linux layer builds the
// very same files, and learns the same way. Only what those files use.
//   - the types and the clocks (GetTickCount64, QueryPerformanceCounter);
//   - files by wide names (_wfsopen, MoveFileExW, DeleteFileW, CreateDirectoryW): UTF-8 names, '\' read as '/';
//   - the "secure" string calls (wcscpy_s, sprintf_s, swprintf_s, ...): bounded copies; a wide format's %s is a wide
//     string, as Microsoft's is (glibc's would be a narrow one);
//   - UTF-8 to and from wide strings (wchar_t is 32 bits here);
//   - the key names of the log (MapVirtualKeyA / GetKeyNameTextA): none - "key 65".
// The hand itself - raw input, XInput, HID - is not here: Linux listens its own way (aml_hand_linux.inl).
#pragma once
#ifndef _WIN32
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef unsigned long long ULONGLONG;
typedef unsigned int DWORD, UINT;
typedef unsigned char BYTE;
typedef unsigned short USHORT, WORD;
typedef long LONG;
typedef void *HANDLE, *HWND;
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#define CP_UTF8 65001
#define MOVEFILE_REPLACE_EXISTING 1
#define _SH_DENYWR 0
#define _SH_DENYNO 0
#define MAPVK_VK_TO_VSC 0
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_CANCEL 0x03
#define VK_MBUTTON 0x04
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06

static inline ULONGLONG GetTickCount64()
{
    return static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

union LARGE_INTEGER { long long QuadPart; };
static inline bool QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000LL; return true; }
static inline bool QueryPerformanceCounter(LARGE_INTEGER *c)
{
    c->QuadPart = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    return true;
}

struct SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; };
static inline void GetLocalTime(SYSTEMTIME *t)
{
    const time_t now = time(nullptr);
    struct tm local = {};
    localtime_r(&now, &local);
    *t = SYSTEMTIME();
    t->wYear = static_cast<WORD>(local.tm_year + 1900); t->wMonth = static_cast<WORD>(local.tm_mon + 1); t->wDay = static_cast<WORD>(local.tm_mday);
    t->wHour = static_cast<WORD>(local.tm_hour); t->wMinute = static_cast<WORD>(local.tm_min); t->wSecond = static_cast<WORD>(local.tm_sec);
}

// UTF-8 <-> wide (UTF-32).
static inline int WideCharToMultiByte(unsigned, unsigned, const wchar_t *in, int, char *out, int size, const char *, bool *)
{
    int n = 0;
    auto put = [&](char c) { if (n < size - 1) out[n] = c; ++n; };
    for (; *in; ++in)
    {
        const uint32_t c = static_cast<uint32_t>(*in);
        if (c < 0x80) put(static_cast<char>(c));
        else if (c < 0x800) { put(static_cast<char>(0xC0 | (c >> 6))); put(static_cast<char>(0x80 | (c & 0x3F))); }
        else if (c < 0x10000) { put(static_cast<char>(0xE0 | (c >> 12))); put(static_cast<char>(0x80 | ((c >> 6) & 0x3F))); put(static_cast<char>(0x80 | (c & 0x3F))); }
        else { put(static_cast<char>(0xF0 | (c >> 18))); put(static_cast<char>(0x80 | ((c >> 12) & 0x3F))); put(static_cast<char>(0x80 | ((c >> 6) & 0x3F))); put(static_cast<char>(0x80 | (c & 0x3F))); }
    }
    if (size > 0) out[n < size ? n : size - 1] = 0;
    return n + 1;
}
static inline int MultiByteToWideChar(unsigned, unsigned, const char *in, int, wchar_t *out, int size)
{
    int n = 0;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(in);
    while (*p && n < size - 1)
    {
        uint32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        while (more-- > 0 && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
        out[n++] = static_cast<wchar_t>(c);
    }
    if (size > 0) out[n] = 0;
    return n + 1;
}
static inline std::string AmlPath(const wchar_t *wide)
{
    char path[4096];
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, path, sizeof(path), nullptr, nullptr);
    for (char *c = path; *c; ++c) if (*c == '\\') *c = '/';
    return path;
}

// Files by wide names.
static inline FILE *_wfsopen(const wchar_t *name, const wchar_t *mode, int)
{
    char narrow[8] = {};
    for (int i = 0; i < 7 && mode[i]; ++i) narrow[i] = static_cast<char>(mode[i]);
    return fopen(AmlPath(name).c_str(), narrow);
}
static inline bool MoveFileExW(const wchar_t *from, const wchar_t *to, unsigned) { return rename(AmlPath(from).c_str(), AmlPath(to).c_str()) == 0; }
static inline bool DeleteFileW(const wchar_t *name) { return unlink(AmlPath(name).c_str()) == 0; }
static inline bool CreateDirectoryW(const wchar_t *name, void *) { return mkdir(AmlPath(name).c_str(), 0755) == 0 || errno == EEXIST; }
static inline DWORD GetEnvironmentVariableA(const char *name, char *out, DWORD size)
{
    const char *value = getenv(name);
    if (!value || !size) return 0;
    snprintf(out, size, "%s", value);
    return static_cast<DWORD>(strlen(out));
}

// The bounded string calls.
static inline int strcpy_s(char *to, size_t size, const char *from) { snprintf(to, size, "%s", from); return 0; }
template <size_t N> static inline int strcpy_s(char (&to)[N], const char *from) { return strcpy_s(to, N, from); }
static inline int vsprintf_bounded(char *to, size_t size, const char *format, va_list args) { return vsnprintf(to, size, format, args); }
static inline int sprintf_s(char *to, size_t size, const char *format, ...)
{
    va_list args; va_start(args, format);
    const int n = vsnprintf(to, size, format, args);
    va_end(args);
    return n;
}
template <size_t N> static inline int sprintf_s(char (&to)[N], const char *format, ...)
{
    va_list args; va_start(args, format);
    const int n = vsnprintf(to, N, format, args);
    va_end(args);
    return n;
}
#define sscanf_s sscanf
#define _strtoui64 strtoull
#define _stricmp strcasecmp
static inline int _wcsicmp(const wchar_t *a, const wchar_t *b)
{
    for (; *a && *b; ++a, ++b) { const wint_t x = towlower(*a), y = towlower(*b); if (x != y) return x < y ? -1 : 1; }
    return *a ? 1 : *b ? -1 : 0;
}
static inline int wcscpy_s(wchar_t *to, size_t size, const wchar_t *from)
{
    size_t i = 0;
    for (; i + 1 < size && from[i]; ++i) to[i] = from[i];
    if (size) to[i] = 0;
    return 0;
}
template <size_t N> static inline int wcscpy_s(wchar_t (&to)[N], const wchar_t *from) { return wcscpy_s(to, N, from); }
template <size_t N> static inline int wcscat_s(wchar_t (&to)[N], const wchar_t *from)
{
    const size_t had = wcslen(to);
    return wcscpy_s(to + had, N - had, from);
}
// A wide format the Microsoft way: "%s" in it is a wide string ("%ls" to glibc).
static inline std::wstring AmlWideFormat(const wchar_t *format)
{
    std::wstring out;
    for (const wchar_t *f = format; *f; ++f)
    {
        out += *f;
        if (*f == L'%' && f[1] == L's') out += L'l';
        else if (*f == L'%' && f[1] == L'%') { out += L'%'; ++f; }
    }
    return out;
}
template <size_t N> static inline int swprintf_s(wchar_t (&to)[N], const wchar_t *format, ...)
{
    const std::wstring fixed = AmlWideFormat(format);
    va_list args; va_start(args, format);
    const int n = vswprintf(to, N, fixed.c_str(), args);
    va_end(args);
    return n;
}

// The key names of the log: not known here ("key 65").
static inline UINT MapVirtualKeyA(UINT, UINT) { return 0; }
static inline int GetKeyNameTextA(LONG, char *, int) { return 0; }
#endif
