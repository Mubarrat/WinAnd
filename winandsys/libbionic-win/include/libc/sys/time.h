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

#ifdef __cplusplus
}
#endif
