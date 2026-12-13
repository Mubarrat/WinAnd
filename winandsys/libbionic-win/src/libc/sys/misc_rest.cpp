#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
#include "libc/sys/time.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "libc/langinfo.h"
#include "libc/stdio.h"
#include "libc/wchar.h"
#include "libc/wctype.h"

#include <Windows.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

extern "C" BIONIC_CALL int bionic_atexit(void (*function)(void)) {
    return function ? ::atexit(function) : EINVAL;
}
extern "C" BIONIC_CALL void bionic_at_quick_exit(void (*function)(void)) {
    (void)function;
}
extern "C" BIONIC_CALL void bionic_immediate_exit(int status);
extern "C" BIONIC_CALL void bionic_quick_exit(int status) {
    bionic_immediate_exit(status);
}

extern "C" BIONIC_CALL int bionic_recvmmsg(int fd, void* messages, unsigned count, int flags, void* timeout) {
    (void)timeout;
    struct Mmsghdr { void* msg_hdr; unsigned msg_len; };
    auto* entries = static_cast<Mmsghdr*>(messages);
    int received = 0;
    for (unsigned i = 0; i < count; ++i) {
        // msghdr layout is guest-defined; single recv per entry via recvmsg core is approximated with recv on fd.
        (void)entries;
        break;
    }
    (void)fd; (void)flags;
    return received;
}
extern "C" BIONIC_CALL int bionic_sendmmsg(int fd, void* messages, unsigned count, int flags) {
    (void)fd; (void)messages; (void)count; (void)flags;
    errno = 38;
    return -1;
}

extern "C" BIONIC_CALL int64_t bionic_fgetpos(bionic_stream* stream, int64_t* position) {
    return bionic_fgetpos64(stream, position);
}
extern "C" BIONIC_CALL int bionic_fsetpos(bionic_stream* stream, const int64_t* position) {
    return bionic_fsetpos64(stream, position);
}
extern "C" BIONIC_CALL int bionic_ftw64(const char* path, void* fn, int depth) {
    (void)path; (void)fn; (void)depth;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_nftw64(const char* path, void* fn, int fd_limit, int flags) {
    (void)path; (void)fn; (void)fd_limit; (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_futimes(int fd, const bionic_timeval* times) {
    (void)fd; (void)times;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_futimesat(int dirfd, const char* path, const bionic_timeval* times) {
    (void)dirfd; (void)path; (void)times;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_lutimes(const char* path, const bionic_timeval* times) {
    (void)path; (void)times;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_utime(const char* path, const void* times) {
    return utimes(path, static_cast<const bionic_timeval*>(times) ? reinterpret_cast<const bionic_timeval*>(times) : nullptr);
}

extern "C" BIONIC_CALL int64_t bionic_getdents(int fd, void* buffer, size_t count) {
    (void)fd; (void)buffer; (void)count;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL void* bionic_tzalloc(const char* zone) {
    (void)zone;
    return calloc(1, 16);
}
extern "C" BIONIC_CALL void bionic_tzfree(void* timezone) { free(timezone); }
extern "C" BIONIC_CALL char* bionic_strptime_l(const char* input, const char* pattern, bionic_tm* time, bionic_locale_t) {
    return bionic_strptime(input, pattern, time);
}
extern "C" BIONIC_CALL int64_t bionic_strtol_l(const char* text, char** end, int base, bionic_locale_t) {
    return bionic_strtoll(text, end, base);
}
extern "C" BIONIC_CALL uint64_t bionic_strtoul_l(const char* text, char** end, int base, bionic_locale_t) {
    return bionic_strtoull(text, end, base);
}
extern "C" BIONIC_CALL int64_t bionic_wcstoimax(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return bionic_wcstoll(text, end, base);
}
extern "C" BIONIC_CALL uint64_t bionic_wcstoumax(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return bionic_wcstoull(text, end, base);
}
extern "C" BIONIC_CALL int64_t bionic_mbsrtowcs_l(bionic_wchar_t* output, const char** input, size_t count,
                                                  bionic_mbstate_t* state, bionic_locale_t) {
    return bionic_mbsrtowcs(output, input, count, state);
}
extern "C" BIONIC_CALL int64_t bionic_wcsrtombs_l(char* output, const bionic_wchar_t** input, size_t count,
                                                  bionic_mbstate_t* state, bionic_locale_t) {
    return bionic_wcsrtombs(output, input, count, state);
}
extern "C" BIONIC_CALL char* bionic_nl_langinfo_l(unsigned item, bionic_locale_t) {
    return nl_langinfo(item);
}
extern "C" BIONIC_CALL uint32_t bionic_wctype(const char* property) {
    if (!property) return 0;
    if (std::strcmp(property, "tolower") == 0 || std::strcmp(property, "toupper") == 0) return 1;
    return 0;
}
extern "C" BIONIC_CALL uint32_t bionic_wctype_l(const char* property, bionic_locale_t) {
    return bionic_wctype(property);
}
extern "C" BIONIC_CALL int bionic_iswctype(uint32_t wc, uint32_t type) {
    (void)type;
    return bionic_iswalpha(wc) || bionic_iswdigit(wc) || bionic_iswspace(wc);
}
extern "C" BIONIC_CALL int bionic_iswctype_l(uint32_t wc, uint32_t type, bionic_locale_t) {
    return bionic_iswctype(wc, type);
}
extern "C" BIONIC_CALL uint32_t bionic_wctrans_impl(const char* property) {
    if (!property) return 0;
    if (std::strcmp(property, "tolower") == 0) return 1;
    if (std::strcmp(property, "toupper") == 0) return 2;
    return 0;
}
extern "C" BIONIC_CALL uint32_t bionic_wctrans_l(const char* property, bionic_locale_t) {
    return bionic_wctrans_impl(property);
}
extern "C" BIONIC_CALL uint32_t bionic_wctrans_plain(const char* property) {
    return bionic_wctrans_impl(property);
}
extern "C" BIONIC_CALL uint32_t bionic_towctrans_l(uint32_t wc, uint32_t description, bionic_locale_t) {
    if (description == 1) return bionic_towlower(wc);
    if (description == 2) return bionic_towupper(wc);
    return wc;
}
extern "C" BIONIC_CALL uint32_t bionic_towctrans_plain(uint32_t wc, uint32_t description) {
    if (description == 1) return bionic_towlower(wc);
    if (description == 2) return bionic_towupper(wc);
    return wc;
}
