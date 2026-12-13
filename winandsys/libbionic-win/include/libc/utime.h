#pragma once
#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/time.h"
struct bionic_utimbuf { int64_t actime; int64_t modtime; };
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_utime(const char* path, const struct bionic_utimbuf* times);
BIONIC_API int bionic_utimes(const char* path, const void* times);
#ifdef __cplusplus
}
#endif
