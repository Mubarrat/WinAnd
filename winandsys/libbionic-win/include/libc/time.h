#pragma once

#include <stdint.h>
#include <stddef.h>
#include "export.h"
#include "libc/locale.h"

struct bionic_tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    int64_t tm_gmtoff;
    const char* tm_zone;
};

/* Windows' CRT timespec has a narrower tv_nsec field. */
struct bionic_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID 3
#define TIMER_ABSTIME 1

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int clock_gettime(int clock, struct bionic_timespec* result);
BIONIC_API int clock_getres(int clock, struct bionic_timespec* resolution);
BIONIC_API int clock_nanosleep(int clock, int flags, const struct bionic_timespec* duration,
                               struct bionic_timespec* remainder);
BIONIC_API int nanosleep(const struct bionic_timespec* duration, struct bionic_timespec* remainder);
BIONIC_API struct bionic_tm* bionic_localtime_r(const int64_t* seconds, struct bionic_tm* out);
BIONIC_API struct bionic_tm* bionic_gmtime_r(const int64_t* seconds, struct bionic_tm* out);
BIONIC_API struct bionic_tm* bionic_localtime(const int64_t* seconds);
BIONIC_API void bionic_tzset(void);
BIONIC_API int64_t bionic_mktime(struct bionic_tm* tm);
BIONIC_API double bionic_difftime(int64_t end, int64_t begin);
BIONIC_API struct bionic_tm* bionic_gmtime(const int64_t* seconds);
BIONIC_API char* bionic_strptime(const char* input, const char* pattern, struct bionic_tm* time);
BIONIC_API size_t bionic_strftime(char* output, size_t size, const char* format,
                                 const struct bionic_tm* calendar);
BIONIC_API size_t bionic_strftime_l(char* output, size_t size, const char* format,
                                   const struct bionic_tm* calendar, bionic_locale_t locale);

BIONIC_API char* bionic_asctime_r(const struct bionic_tm* tm, char* buffer);
BIONIC_API char* bionic_ctime_r(const int64_t* seconds, char* buffer);
BIONIC_API char* bionic_asctime(const struct bionic_tm* tm);
BIONIC_API char* bionic_ctime(const int64_t* seconds);
BIONIC_API int64_t bionic_timegm(struct bionic_tm* tm);
BIONIC_API int64_t bionic_timelocal(struct bionic_tm* tm);
BIONIC_API int64_t bionic_clock(void);
BIONIC_API int bionic_clock_settime(int clock, const struct bionic_timespec* time);

#ifdef __cplusplus
}
#endif
