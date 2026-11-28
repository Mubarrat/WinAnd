#pragma once

#include "export.h"

#define PIDFD_NONBLOCK 04000

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int pidfd_open(int pid, unsigned flags);
#ifdef __cplusplus
}
#endif
