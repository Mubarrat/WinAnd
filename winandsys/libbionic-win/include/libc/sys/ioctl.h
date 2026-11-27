#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int ioctl(int fd, int request, ...);

#ifdef __cplusplus
}
#endif
