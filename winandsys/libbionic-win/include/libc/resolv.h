#pragma once

#include <stddef.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int __b64_ntop(const unsigned char* source, size_t size, char* destination,
                         size_t capacity);
#define b64_ntop __b64_ntop

#ifdef __cplusplus
}
#endif
