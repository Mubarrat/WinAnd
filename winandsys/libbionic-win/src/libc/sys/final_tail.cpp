#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/mman.h"
#include "libc/sys/stat.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "libc/wchar.h"
#include "libc/mntent.h"

#include <Windows.h>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" BIONIC_CALL int bionic__Fork(void) {
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic___futex_wait(void* address, uint32_t expected, const bionic_timespec* timeout) {
    (void)timeout;
    if (!address) { errno = 14; return -1; }
    volatile uint32_t current = *static_cast<volatile uint32_t*>(address);
    if (current != expected) { errno = 11; return -1; }
    // No futex queue backing; block briefly via WaitOnAddress when possible.
    uint32_t expected_copy = expected;
    const BOOL waited = WaitOnAddress(address, &expected_copy, sizeof(expected_copy),
                                      timeout ? static_cast<DWORD>(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000) : INFINITE);
    if (!waited && GetLastError() == ERROR_TIMEOUT) { errno = 110; return -1; }
    return 0;
}
extern "C" BIONIC_CALL int bionic___futex_wake(void* address, int wake_all) {
    if (!address) { errno = 14; return -1; }
    if (wake_all) WakeByAddressAll(address);
    else WakeByAddressSingle(address);
    return 0;
}
extern "C" BIONIC_CALL int* __h_errno_location(void);
extern "C" BIONIC_CALL int bionic_res_query(const char* name, int rrclass, int rrtype, unsigned char* answer, int answer_len);
extern "C" BIONIC_CALL bionic_long_double bionic_nanl(const char* tag);

extern "C" BIONIC_CALL int* bionic___get_h_errno(void) {
    return __h_errno_location();
}
extern "C" BIONIC_CALL void* bionic___get_thread(void) { return nullptr; }
extern "C" BIONIC_CALL void* bionic___get_tls(void) { return nullptr; }
extern "C" BIONIC_CALL int64_t bionic___gnu_ldivmod_helper(int64_t a, int64_t b, int64_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (remainder) *remainder = a % b;
    return a / b;
}
extern "C" BIONIC_CALL uint64_t bionic___gnu_uldivmod_helper(uint64_t a, uint64_t b, uint64_t* remainder) {
    if (b == 0) { if (remainder) *remainder = 0; return 0; }
    if (remainder) *remainder = a % b;
    return a / b;
}
extern "C" BIONIC_CALL void bionic___putlong(uint32_t value, unsigned char* destination) {
    destination[0] = static_cast<unsigned char>(value >> 24);
    destination[1] = static_cast<unsigned char>(value >> 16);
    destination[2] = static_cast<unsigned char>(value >> 8);
    destination[3] = static_cast<unsigned char>(value);
}
extern "C" BIONIC_CALL void bionic___putshort(uint16_t value, unsigned char* destination) {
    destination[0] = static_cast<unsigned char>(value >> 8);
    destination[1] = static_cast<unsigned char>(value);
}
extern "C" BIONIC_CALL int bionic___res_querydomain(const char* name, int rrclass, int rrtype,
                                                    unsigned char* answer, int answer_len) {
    return bionic_res_query(name, rrclass, rrtype, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___res_nquerydomain(void* res, const char* name, int rrclass, int rrtype,
                                                      unsigned char* answer, int answer_len) {
    (void)res;
    return bionic_res_query(name, rrclass, rrtype, answer, answer_len);
}
extern "C" BIONIC_CALL int bionic___sclose(int fd) { return close(fd); }
extern "C" BIONIC_CALL int bionic___sdidinit(void) { return 0; }
extern "C" BIONIC_CALL int bionic___sflags(void* fp, const char* mode) {
    (void)fp; (void)mode;
    return 0;
}
extern "C" BIONIC_CALL int bionic___sfp(void) { return 0; }
extern "C" BIONIC_CALL int bionic___sglue(void) { return 0; }
extern "C" BIONIC_CALL int bionic___sinit(void) { return 0; }
extern "C" BIONIC_CALL int bionic___smakebuf(bionic_stream* stream) { return stream ? 0 : -1; }
extern "C" BIONIC_CALL int64_t bionic___sread(void* cookie, char* buffer, int length) {
    (void)cookie;
    return read(0, buffer, static_cast<size_t>(length));
}
extern "C" BIONIC_CALL int bionic___srefill(bionic_stream* stream) { (void)stream; return 0; }
extern "C" BIONIC_CALL int bionic___srget(bionic_stream* stream) { return bionic_fgetc(stream); }
extern "C" BIONIC_CALL int64_t bionic___sseek(void* cookie, int64_t offset, int whence) {
    (void)cookie; (void)offset; (void)whence;
    return 0;
}
extern "C" BIONIC_CALL int bionic___swbuf(int ch, bionic_stream* stream) { return bionic_fputc(ch, stream); }
extern "C" BIONIC_CALL int64_t bionic___swrite(void* cookie, const char* buffer, int length) {
    (void)cookie;
    return write(1, buffer, static_cast<size_t>(length));
}
extern "C" BIONIC_CALL int bionic___swsetup(bionic_stream* stream) { (void)stream; return 0; }
extern "C" BIONIC_CALL int bionic__fwalk(void* callback) {
    (void)callback;
    return 0;
}
extern "C" BIONIC_CALL int64_t bionic__getlong(bionic_stream* stream) {
    return bionic_ftell(stream);
}
extern "C" BIONIC_CALL int bionic__getshort(bionic_stream* stream) {
    return bionic_fgetc(stream);
}
extern "C" BIONIC_CALL void* bionic_catopen(const char* name, int flags) {
    (void)name; (void)flags;
    errno = 38;
    return nullptr;
}
extern "C" BIONIC_CALL char* bionic_catgets(void* catalog, int set, int number, const char* fallback) {
    (void)catalog; (void)set; (void)number;
    return const_cast<char*>(fallback);
}
extern "C" BIONIC_CALL int bionic_catclose(void* catalog) {
    (void)catalog;
    return 0;
}
extern "C" BIONIC_CALL char* bionic_has_mntopt(const char* options, const char* opt) {
    (void)options; (void)opt;
    return nullptr;
}
extern "C" BIONIC_CALL int bionic_nsdispatch(void* services, int service_count, const char* name, void* funcs, void* arg) {
    (void)services; (void)service_count; (void)name; (void)funcs; (void)arg;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_putw(int value, bionic_stream* stream) {
    unsigned char bytes[4] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8),
                              static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 24)};
    return bionic_fwrite(bytes, 1, 4, stream) == 4 ? value : -1;
}
extern "C" BIONIC_CALL double bionic_remquo(double x, double y, int* quotient) {
    if (quotient) *quotient = 0;
    if (y == 0.0) { errno = 22; return std::numeric_limits<double>::quiet_NaN(); }
    const double q = std::nearbyint(x / y);
    if (quotient) *quotient = static_cast<int>(q);
    return x - q * y;
}
extern "C" BIONIC_CALL float bionic_remquof(float x, float y, int* quotient) {
    return static_cast<float>(bionic_remquo(x, y, quotient));
}
extern "C" BIONIC_CALL bionic_long_double bionic_remquol(bionic_long_double x, bionic_long_double y, int* quotient) {
    if (quotient) *quotient = 0;
    return bionic_nanl(nullptr);
}
extern "C" BIONIC_CALL void bionic_setbuffer(bionic_stream* stream, char* buffer, size_t size) {
    bionic_setvbuf(stream, buffer, 0, size);
}
extern "C" BIONIC_CALL int bionic_setlinebuf(bionic_stream* stream) {
    return bionic_setvbuf(stream, nullptr, 1, 0);
}
extern "C" BIONIC_CALL int bionic_setpgrp(void) {
    return 0;
}
extern "C" BIONIC_CALL int bionic_signgam(void) { return 1; }
extern "C" BIONIC_CALL int64_t bionic_strtotimeval(const char* text, bionic_timeval* value) {
    (void)text; (void)value;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL const char** bionic_sys_signame_table() {
    static const char* names[] = {
        "", "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS",
        "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM",
        "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN",
        "SIGTTOU", "SIGURG", "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH",
        "SIGIO", "SIGPWR", "SIGSYS", nullptr};
    return names;
}
extern "C" BIONIC_CALL BIONIC_API const char** bionic_sys_signame_data() {
    return bionic_sys_signame_table();
}
extern "C" BIONIC_CALL int32_t* bionic_wcs_cat_impl(int32_t* destination, const int32_t* source) {
    int32_t* tail = destination + bionic_wcslen(destination);
    while (*source) *tail++ = *source++;
    *tail = 0;
    return destination;
}
extern "C" BIONIC_CALL double bionic_wcstod_l(const bionic_wchar_t* text, bionic_wchar_t** end, bionic_locale_t) {
    return bionic_wcstod(text, end);
}
extern "C" BIONIC_CALL float bionic_wcstof_l(const bionic_wchar_t* text, bionic_wchar_t** end, bionic_locale_t) {
    return bionic_wcstof(text, end);
}
extern "C" BIONIC_CALL int64_t bionic_wcstol_l(const bionic_wchar_t* text, bionic_wchar_t** end, int base, bionic_locale_t) {
    return bionic_wcstol(text, end, base);
}
extern "C" BIONIC_CALL int64_t bionic_wcstoll_l(const bionic_wchar_t* text, bionic_wchar_t** end, int base, bionic_locale_t) {
    return bionic_wcstoll(text, end, base);
}
extern "C" BIONIC_CALL uint64_t bionic_wcstoul_l(const bionic_wchar_t* text, bionic_wchar_t** end, int base, bionic_locale_t) {
    return bionic_wcstoul(text, end, base);
}
extern "C" BIONIC_CALL uint64_t bionic_wcstoull_l(const bionic_wchar_t* text, bionic_wchar_t** end, int base, bionic_locale_t) {
    return bionic_wcstoull(text, end, base);
}
extern "C" BIONIC_CALL bionic_long_double bionic_wcstold_l(const bionic_wchar_t* text, bionic_wchar_t** end, bionic_locale_t) {
    return bionic_wcstold(text, end);
}
extern "C" BIONIC_CALL int bionic_open_wmemstream_impl(int32_t** buffer, size_t* size) {
    if (!buffer || !size) { errno = 14; return -1; }
    *buffer = nullptr;
    *size = 0;
    // Wide memstream via fmemopen on wchar buffer is approximated by narrow
    // memstream storage; guests needing full wchar stream semantics get
    // ENOSYS honestly.
    errno = 38;
    return -1;
}
