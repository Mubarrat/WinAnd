#pragma once

#include "libc/time.h"

/* The WinSock timeval uses 32-bit long fields. */
struct bionic_timeval {
    int64_t tv_sec;
    int64_t tv_usec;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int gettimeofday(struct bionic_timeval* value, void* timezone);
BIONIC_API int bionic_settimeofday(const struct bionic_timeval* tv, const void* timezone);
BIONIC_API int bionic_adjtimex(void* buf);
BIONIC_API int64_t bionic_times(void* buf);
BIONIC_API int bionic_ftime(void* buf);
BIONIC_API int utimes(const char* path, const struct bionic_timeval times[2]);

#ifdef __cplusplus
}
#endif
