#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int* __errno(void);

#ifdef __cplusplus
}
#endif

#undef errno
#define errno (*__errno())
