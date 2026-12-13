#pragma once
/* WinAnd swap shim. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_swapon(const char* path, int flags);
BIONIC_API int bionic_swapoff(const char* path);
#ifdef __cplusplus
}
#endif
