/* glibc_compat.c - the shipped files built on a new Linux start on older ones too (Ubuntu 22.04, Debian 12, SteamOS).
 *
 * A program built against glibc 2.38 or newer asks for the C library's C23 number readers (__isoc23_strtol and the
 * like: strtol, atoi and sscanf are sent to them by the new headers), and the C++ runtime linked in asks for
 * arc4random (glibc 2.36). Here they are, made of what every glibc has: the readers of before C23 (the one difference:
 * C23's take "0b101" too, which nothing here reads) and the kernel's getrandom. Hidden: they are this file's own and
 * the game's C library never sees them. C, not C++, and without the C library's headers - those would send the calls
 * below to the C23 names again. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define MINE __attribute__((visibility("hidden")))

long old_strtol(const char *, char **, int) __asm__("strtol");
unsigned long old_strtoul(const char *, char **, int) __asm__("strtoul");
long long old_strtoll(const char *, char **, int) __asm__("strtoll");
unsigned long long old_strtoull(const char *, char **, int) __asm__("strtoull");
int old_vsscanf(const char *, const char *, va_list) __asm__("vsscanf");
int old_vfscanf(void *, const char *, va_list) __asm__("vfscanf");
long old_getrandom(void *, size_t, unsigned int) __asm__("getrandom");

MINE long __isoc23_strtol(const char *s, char **end, int base) { return old_strtol(s, end, base); }
MINE unsigned long __isoc23_strtoul(const char *s, char **end, int base) { return old_strtoul(s, end, base); }
MINE long long __isoc23_strtoll(const char *s, char **end, int base) { return old_strtoll(s, end, base); }
MINE unsigned long long __isoc23_strtoull(const char *s, char **end, int base) { return old_strtoull(s, end, base); }
MINE int __isoc23_vsscanf(const char *s, const char *format, va_list args) { return old_vsscanf(s, format, args); }
MINE int __isoc23_sscanf(const char *s, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const int read = old_vsscanf(s, format, args);
    va_end(args);
    return read;
}
MINE int __isoc23_vfscanf(void *file, const char *format, va_list args) { return old_vfscanf(file, format, args); }

MINE void arc4random_buf(void *into, size_t bytes)
{
    unsigned char *p = (unsigned char *)into;
    while (bytes > 0)
    {
        const long got = old_getrandom(p, bytes, 0);
        if (got <= 0) continue;
        p += got;
        bytes -= (size_t)got;
    }
}
MINE uint32_t arc4random(void)
{
    uint32_t value;
    arc4random_buf(&value, sizeof(value));
    return value;
}
MINE uint32_t arc4random_uniform(uint32_t upper)
{
    if (upper < 2) return 0;
    const uint32_t floor = (uint32_t)(-upper) % upper;
    for (;;)
    {
        const uint32_t value = arc4random();
        if (value >= floor) return value % upper;
    }
}
