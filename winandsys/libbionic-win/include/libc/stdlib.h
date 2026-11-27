#pragma once

#include <stdlib.h>
#include <stdint.h>
#include "export.h"
#include "libc/malloc.h"
#include "libc/locale.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API uint32_t arc4random(void);
BIONIC_API void arc4random_buf(void* buffer, size_t size);
BIONIC_API uint32_t arc4random_uniform(uint32_t bound);
BIONIC_API int64_t bionic_strtoll(const char* text, char** end, int base);
BIONIC_API uint64_t bionic_strtoull(const char* text, char** end, int base);
BIONIC_API int64_t bionic_strtoll_l(const char* text, char** end, int base, bionic_locale_t locale);
BIONIC_API uint64_t bionic_strtoull_l(const char* text, char** end, int base, bionic_locale_t locale);
BIONIC_API double bionic_strtod(const char* text, char** end);
BIONIC_API float bionic_strtof(const char* text, char** end);
BIONIC_API double bionic_strtod_l(const char* text, char** end, bionic_locale_t locale);
BIONIC_API float bionic_strtof_l(const char* text, char** end, bionic_locale_t locale);
BIONIC_API char* bionic_getenv(const char* name);
BIONIC_API const char* getprogname(void);

#ifdef __cplusplus
}
#endif
