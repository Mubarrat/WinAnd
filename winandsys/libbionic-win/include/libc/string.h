#pragma once

#include <stddef.h>
#include <string.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API void* memmem(const void* haystack, size_t haystack_size,
                       const void* needle, size_t needle_size);
BIONIC_API char* stpncpy(char* destination, const char* source, size_t count);
BIONIC_API size_t strlcpy(char* destination, const char* source, size_t capacity);
BIONIC_API size_t strlcat(char* destination, const char* source, size_t capacity);
BIONIC_API char* strsep(char** cursor, const char* delimiters);
BIONIC_API char* bionic_strdup(const char* source);
BIONIC_API char* strndup(const char* source, size_t limit);

#ifdef __cplusplus
}
#endif
