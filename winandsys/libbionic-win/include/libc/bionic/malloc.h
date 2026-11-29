#pragma once

#include <stdbool.h>
#include "libc/malloc.h"

#define M_GET_PROCESS_PROFILEABLE 9
#define M_MEMTAG_STACK_IS_ON 11

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API bool android_mallopt(int opcode, void* argument, size_t size);
#ifdef __cplusplus
}
#endif
