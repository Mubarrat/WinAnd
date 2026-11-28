#pragma once

#include "export.h"

struct sched_param {
    int sched_priority;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int sched_yield(void);
BIONIC_API int sched_getparam(int thread, struct sched_param* param);
BIONIC_API int sched_getscheduler(int thread);

#ifdef __cplusplus
}
#endif
