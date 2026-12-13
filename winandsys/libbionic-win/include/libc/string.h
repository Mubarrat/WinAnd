#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "export.h"
#include "libc/locale.h"
#include "libc/wchar.h"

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

BIONIC_API char* bionic_strncat(char* destination, const char* source, size_t count);
BIONIC_API void* bionic_mempcpy(void* destination, const void* source, size_t size);
BIONIC_API void bionic_bcopy(const void* source, void* destination, size_t size);
BIONIC_API void bionic_bzero_void(void* destination, size_t size);
BIONIC_API int bionic_strcasecmp_l(const char* left, const char* right, bionic_locale_t locale);
BIONIC_API int bionic_strncasecmp_l(const char* left, const char* right, size_t count, bionic_locale_t locale);
BIONIC_API char* bionic_index(const char* text, int value);
BIONIC_API char* bionic_rindex(const char* text, int value);
BIONIC_API int bionic_str2sig(const char* name, int* signal);
BIONIC_API int sig2str(int signal, char* name);
BIONIC_API char* bionic_basename_r(const char* path, char* buffer);
BIONIC_API char* bionic_dirname_r(const char* path, char* buffer);
BIONIC_API int bionic_mblen(const char* text, size_t size);
BIONIC_API int bionic_wctomb(char* output, uint32_t value);
BIONIC_API int64_t bionic_mbstowcs(bionic_wchar_t* output, const char* input, size_t count);
BIONIC_API int64_t bionic_wcstombs(char* output, const bionic_wchar_t* input, size_t count);
BIONIC_API int bionic_wcwidth(uint32_t value);
BIONIC_API int bionic_wcswidth(const bionic_wchar_t* text, size_t count);
BIONIC_API size_t bionic_mbrtoc16(uint16_t* output, const char* input, size_t size, void* state);
BIONIC_API size_t bionic_mbrtoc32(uint32_t* output, const char* input, size_t size, void* state);
BIONIC_API size_t bionic_c16rtomb(char* output, uint16_t value, void* state);
BIONIC_API size_t bionic_c32rtomb(char* output, uint32_t value, void* state);

#ifdef __cplusplus
}
#endif
