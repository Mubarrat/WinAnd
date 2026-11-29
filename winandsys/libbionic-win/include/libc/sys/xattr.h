#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#define XATTR_CREATE 1
#define XATTR_REPLACE 2

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int64_t getxattr(const char*, const char*, void*, size_t);
BIONIC_API int64_t lgetxattr(const char*, const char*, void*, size_t);
BIONIC_API int64_t fgetxattr(int, const char*, void*, size_t);
BIONIC_API int64_t listxattr(const char*, char*, size_t);
BIONIC_API int64_t llistxattr(const char*, char*, size_t);
BIONIC_API int64_t flistxattr(int, char*, size_t);
BIONIC_API int setxattr(const char*, const char*, const void*, size_t, int);
BIONIC_API int lsetxattr(const char*, const char*, const void*, size_t, int);
BIONIC_API int fsetxattr(int, const char*, const void*, size_t, int);
BIONIC_API int removexattr(const char*, const char*);
BIONIC_API int lremovexattr(const char*, const char*);
BIONIC_API int fremovexattr(int, const char*);

#ifdef __cplusplus
}
#endif
