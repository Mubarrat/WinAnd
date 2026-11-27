#pragma once

#include <stddef.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int strcasecmp(const char* left, const char* right);
BIONIC_API int strncasecmp(const char* left, const char* right, size_t count);

#ifdef __cplusplus
}
#endif
