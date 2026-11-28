#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/locale.h"
#include "libc/stdlib.h"

typedef int32_t bionic_wchar_t;
typedef struct {
    unsigned char sequence[4];
    unsigned char reserved[4];
} bionic_mbstate_t;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int bionic_mbsinit(const bionic_mbstate_t* state);
BIONIC_API size_t bionic_mbrtowc(bionic_wchar_t* out, const char* input, size_t size, bionic_mbstate_t* state);
BIONIC_API size_t bionic_mbrlen(const char* input, size_t size, bionic_mbstate_t* state);
BIONIC_API int bionic_mbtowc(bionic_wchar_t* out, const char* input, size_t size);
BIONIC_API size_t bionic_wcrtomb(char* out, bionic_wchar_t value, bionic_mbstate_t* state);
BIONIC_API uint32_t bionic_btowc(int ch);
BIONIC_API int bionic_wctob(uint32_t ch);
BIONIC_API size_t bionic_mbsnrtowcs(bionic_wchar_t* out, const char** input, size_t bytes, size_t count, bionic_mbstate_t* state);
BIONIC_API size_t bionic_mbsrtowcs(bionic_wchar_t* out, const char** input, size_t count, bionic_mbstate_t* state);
BIONIC_API size_t bionic_wcsnrtombs(char* out, const bionic_wchar_t** input, size_t count, size_t bytes, bionic_mbstate_t* state);
BIONIC_API size_t bionic_wcsrtombs(char* out, const bionic_wchar_t** input, size_t bytes, bionic_mbstate_t* state);
BIONIC_API size_t bionic_wcslen(const bionic_wchar_t* text);
BIONIC_API size_t bionic_wcsnlen(const bionic_wchar_t* text, size_t count);
BIONIC_API int bionic_wcscmp(const bionic_wchar_t* left, const bionic_wchar_t* right);
BIONIC_API int bionic_wcsncmp(const bionic_wchar_t* left, const bionic_wchar_t* right, size_t count);
BIONIC_API bionic_wchar_t* bionic_wcscpy(bionic_wchar_t* out, const bionic_wchar_t* text);
BIONIC_API bionic_wchar_t* bionic_wcsncpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count);
BIONIC_API bionic_wchar_t* bionic_wcpcpy(bionic_wchar_t* out, const bionic_wchar_t* text);
BIONIC_API bionic_wchar_t* bionic_wcpncpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count);
BIONIC_API bionic_wchar_t* bionic_wcschr(const bionic_wchar_t* text, bionic_wchar_t ch);
BIONIC_API bionic_wchar_t* bionic_wcsrchr(const bionic_wchar_t* text, bionic_wchar_t ch);
BIONIC_API bionic_wchar_t* bionic_wcsstr(const bionic_wchar_t* text, const bionic_wchar_t* needle);
BIONIC_API bionic_wchar_t* bionic_wmemcpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count);
BIONIC_API bionic_wchar_t* bionic_wmemmove(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count);
BIONIC_API bionic_wchar_t* bionic_wmemset(bionic_wchar_t* out, bionic_wchar_t ch, size_t count);
BIONIC_API int bionic_wcscoll(const bionic_wchar_t* left, const bionic_wchar_t* right);
BIONIC_API int bionic_wcscoll_l(const bionic_wchar_t* left, const bionic_wchar_t* right, bionic_locale_t locale);
BIONIC_API size_t bionic_wcsxfrm(bionic_wchar_t* out, const bionic_wchar_t* input, size_t count);
BIONIC_API size_t bionic_wcsxfrm_l(bionic_wchar_t* out, const bionic_wchar_t* input, size_t count, bionic_locale_t locale);
BIONIC_API bionic_wchar_t* bionic_wmemchr(const bionic_wchar_t* data, bionic_wchar_t value, size_t count);
BIONIC_API int bionic_wmemcmp(const bionic_wchar_t* left, const bionic_wchar_t* right, size_t count);
BIONIC_API double bionic_wcstod(const bionic_wchar_t* text, bionic_wchar_t** end);
BIONIC_API int bionic_vswprintf(bionic_wchar_t* out, size_t size, const bionic_wchar_t* text,
                               const void* args);
#if defined(_WIN32)
BIONIC_API bionic_long_double bionic_wcstold(const bionic_wchar_t* text, bionic_wchar_t** end);
#endif
BIONIC_API float bionic_wcstof(const bionic_wchar_t* text, bionic_wchar_t** end);
BIONIC_API int64_t bionic_wcstol(const bionic_wchar_t* text, bionic_wchar_t** end, int base);
BIONIC_API int64_t bionic_wcstoll(const bionic_wchar_t* text, bionic_wchar_t** end, int base);
BIONIC_API uint64_t bionic_wcstoul(const bionic_wchar_t* text, bionic_wchar_t** end, int base);
BIONIC_API uint64_t bionic_wcstoull(const bionic_wchar_t* text, bionic_wchar_t** end, int base);

#ifdef __cplusplus
}
#endif
