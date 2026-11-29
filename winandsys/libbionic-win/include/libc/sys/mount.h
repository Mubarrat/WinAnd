#pragma once

#include <stdint.h>
#include "export.h"

#define MS_BIND 4096U
#define MNT_DETACH 2

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int mount(const char* source, const char* target, const char* filesystem,
                    uint64_t flags, const void* data);
BIONIC_API int umount2(const char* target, int flags);
#ifdef __cplusplus
}
#endif
