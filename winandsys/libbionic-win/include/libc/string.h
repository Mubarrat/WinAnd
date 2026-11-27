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
BIONIC_API void* memrchr(const void* buffer, int value, size_t size);
BIONIC_API char* strchrnul(const char* text, int value);
BIONIC_API char* bionic_strerror(int error_number);
BIONIC_API int strerror_r(int error_number, char* buffer, size_t capacity);
BIONIC_API const char* strerrorname_np(int error_number);

#ifdef __cplusplus
}
#endif
