#pragma once

#include <stdint.h>
#include "export.h"

#define _LINUX_CAPABILITY_VERSION_1 0x19980330
#define _LINUX_CAPABILITY_VERSION_2 0x20071026
#define _LINUX_CAPABILITY_VERSION_3 0x20080522
#define _LINUX_CAPABILITY_U32S_1 1
#define _LINUX_CAPABILITY_U32S_2 2
#define _LINUX_CAPABILITY_U32S_3 2

typedef struct __user_cap_header_struct {
    uint32_t version;
    int32_t pid;
} *cap_user_header_t;

typedef struct __user_cap_data_struct {
    uint32_t effective;
    uint32_t permitted;
    uint32_t inheritable;
} *cap_user_data_t;

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int capget(cap_user_header_t header, cap_user_data_t data);
BIONIC_API int capset(cap_user_header_t header, const struct __user_cap_data_struct* data);
#ifdef __cplusplus
}
#endif
