#pragma once

#include "libc/sys/time.h"

#define RUSAGE_SELF 0
#define RUSAGE_CHILDREN (-1)
#define RUSAGE_THREAD 1
#define PRIO_PROCESS 0
#define RLIMIT_STACK 3
#define RLIMIT_NOFILE 7
#define RLIM_INFINITY UINT64_MAX

struct rlimit { uint64_t rlim_cur, rlim_max; };
struct rlimit64 { uint64_t rlim_cur, rlim_max; };

struct bionic_rusage {
    struct bionic_timeval ru_utime, ru_stime;
    int64_t ru_maxrss, ru_ixrss, ru_idrss, ru_isrss, ru_minflt, ru_majflt, ru_nswap;
    int64_t ru_inblock, ru_oublock, ru_msgsnd, ru_msgrcv, ru_nsignals, ru_nvcsw, ru_nivcsw;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int getrusage(int who, struct bionic_rusage* usage);
BIONIC_API int getrlimit(int resource, struct rlimit* limit);
BIONIC_API int getrlimit64(int resource, struct rlimit64* limit);
BIONIC_API int setrlimit(int resource, const struct rlimit* limit);
BIONIC_API int setrlimit64(int resource, const struct rlimit64* limit);
BIONIC_API int getpriority(int which, uint32_t who);
BIONIC_API int setpriority(int which, uint32_t who, int priority);

#ifdef __cplusplus
}
#endif
