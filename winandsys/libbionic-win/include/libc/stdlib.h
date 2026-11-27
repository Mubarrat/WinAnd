#pragma once

#include <stdlib.h>
#include <stdint.h>
#include "export.h"
#include "libc/malloc.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API uint32_t arc4random(void);
BIONIC_API void arc4random_buf(void* buffer, size_t size);
BIONIC_API uint32_t arc4random_uniform(uint32_t bound);
BIONIC_API int64_t bionic_strtoll(const char* text, char** end, int base);
BIONIC_API uint64_t bionic_strtoull(const char* text, char** end, int base);
BIONIC_API char* bionic_getenv(const char* name);

#ifdef __cplusplus
}
#endif
