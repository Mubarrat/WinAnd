#pragma once

#include <stddef.h>
#include <string.h>
#include "export.h"
#include "libc/locale.h"

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API char* bionic_strcpy(char* destination, const char* source);
BIONIC_API char* bionic_strcat(char* destination, const char* source);

BIONIC_API void* memmem(const void* haystack, size_t haystack_size,
                       const void* needle, size_t needle_size);
BIONIC_API char* stpncpy(char* destination, const char* source, size_t count);
BIONIC_API char* stpcpy(char* destination, const char* source);
BIONIC_API void* bionic_memccpy(void* destination, const void* source, int stop, size_t count);
BIONIC_API char* strcasestr(const char* haystack, const char* needle);
BIONIC_API char* strtok_r(char* text, const char* delimiters, char** cursor);
BIONIC_API char* bionic_strtok(char* text, const char* delimiters);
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
BIONIC_API char* strsignal(int signal);
BIONIC_API int bionic_strcoll(const char* left, const char* right);
BIONIC_API int bionic_strcoll_l(const char* left, const char* right, bionic_locale_t locale);
BIONIC_API size_t bionic_strxfrm(char* destination, const char* source, size_t capacity);
BIONIC_API size_t bionic_strxfrm_l(char* destination, const char* source, size_t capacity,
                                  bionic_locale_t locale);

#ifdef __cplusplus
}
#endif
