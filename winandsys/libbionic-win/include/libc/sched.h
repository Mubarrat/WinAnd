#pragma once

#include "export.h"
#include <stddef.h>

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

#ifdef __cplusplus
}
#endif
