#pragma once

#include "libc/time.h"

#define TFD_NONBLOCK 00004000
#define TFD_CLOEXEC 02000000
#define TFD_TIMER_ABSTIME 1
#define TFD_TIMER_CANCEL_ON_SET 2

struct bionic_itimerspec {
    struct bionic_timespec it_interval;
    struct bionic_timespec it_value;
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int timerfd_create(int clock, int flags);
BIONIC_API int timerfd_settime(int fd, int flags, const struct bionic_itimerspec* value,
                               struct bionic_itimerspec* previous);
BIONIC_API int timerfd_gettime(int fd, struct bionic_itimerspec* value);
#ifdef __cplusplus
}
#endif
