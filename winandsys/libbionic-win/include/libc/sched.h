#pragma once

#include "export.h"
#include <stddef.h>
#include <stdint.h>

#define SCHED_NORMAL 0
#define SCHED_OTHER SCHED_NORMAL
#define SCHED_FIFO 1
#define SCHED_RR 2
#define SCHED_BATCH 3
#define SCHED_IDLE 5
#define SCHED_DEADLINE 6

struct sched_attr {
    uint32_t size;
    uint32_t sched_policy;
    uint64_t sched_flags;
    uint32_t sched_nice;
    uint32_t sched_priority;
    uint64_t sched_runtime;
    uint64_t sched_deadline;
    uint64_t sched_period;
};

struct sched_param {
    int sched_priority;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int __sched_cpucount(size_t size, const void* set);
BIONIC_API int sched_yield(void);
BIONIC_API int clone(int (BIONIC_CALL *entry)(void*), void* child_stack, int flags,
                     void* argument, ...);
BIONIC_API int unshare(int flags);
BIONIC_API int sched_getparam(int thread, struct sched_param* param);
BIONIC_API int sched_getscheduler(int thread);
BIONIC_API int sched_getcpu(void);
BIONIC_API int sched_getaffinity(int thread, size_t size, void* mask);
BIONIC_API int sched_setaffinity(int thread, size_t size, const void* mask);
BIONIC_API int sched_get_priority_min(int policy);
BIONIC_API int sched_get_priority_max(int policy);
BIONIC_API int sched_setscheduler(int thread, int policy, const struct sched_param* param);

BIONIC_API int sched_setparam(int thread, const struct sched_param* param);
BIONIC_API int sched_rr_get_interval(int thread, void* interval);
BIONIC_API int sched_getattr(int thread, struct sched_attr* attr, unsigned int flags);
BIONIC_API int sched_setattr(int thread, const struct sched_attr* attr, unsigned int flags);

#ifdef __cplusplus
}
#endif
