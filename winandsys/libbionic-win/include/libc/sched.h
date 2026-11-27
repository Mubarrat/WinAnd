#pragma once

#include "export.h"

struct sched_param {
    int sched_priority;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int sched_yield(void);

#ifdef __cplusplus
}
#endif
