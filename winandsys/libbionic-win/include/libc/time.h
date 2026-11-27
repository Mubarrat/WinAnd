#pragma once

#include <stdint.h>
#include "export.h"

/* Windows' CRT timespec has a narrower tv_nsec field. */
struct bionic_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define TIMER_ABSTIME 1

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int clock_gettime(int clock, struct bionic_timespec* result);
BIONIC_API int clock_getres(int clock, struct bionic_timespec* resolution);
BIONIC_API int clock_nanosleep(int clock, int flags, const struct bionic_timespec* duration,
                               struct bionic_timespec* remainder);
BIONIC_API int nanosleep(const struct bionic_timespec* duration, struct bionic_timespec* remainder);

#ifdef __cplusplus
}
#endif
