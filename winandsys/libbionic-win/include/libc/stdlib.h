#pragma once

#include <stdlib.h>
#include <stdint.h>
#include "export.h"
#include "libc/malloc.h"
#include "libc/locale.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API __attribute__((noreturn)) void bionic_abort(void);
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
#if defined(_WIN32)
typedef unsigned char bionic_long_double __attribute__((vector_size(16)));
BIONIC_API bionic_long_double bionic_frexpl(bionic_long_double value, int* exponent);
BIONIC_API bionic_long_double bionic_ldexpl(bionic_long_double value, int power);
BIONIC_API bionic_long_double bionic_strtold(const char* text, char** end);
BIONIC_API bionic_long_double bionic_strtold_l(const char* text, char** end, bionic_locale_t locale);
#endif
BIONIC_API float bionic_strtof_l(const char* text, char** end, bionic_locale_t locale);
BIONIC_API char* bionic_getenv(const char* name);
BIONIC_API int bionic_unsetenv(const char* name);
BIONIC_API int setenv(const char* name, const char* value, int overwrite);
BIONIC_API char* secure_getenv(const char* name);
BIONIC_API const char* getprogname(void);
BIONIC_API void setprogname(const char* name);
typedef int (BIONIC_CALL *bionic_compare_fn)(const void*, const void*);
BIONIC_API void bionic_qsort(void* base, size_t count, size_t size, bionic_compare_fn compare);
BIONIC_API int bionic_rand(void);
BIONIC_API int64_t nrand48(unsigned short seed[3]);
BIONIC_API int rand_r(unsigned* seed);
BIONIC_API void bionic_srand(unsigned seed);
BIONIC_API char* mkdtemp(char* pattern);
BIONIC_API char* realpath(const char* path, char* resolved);
BIONIC_API int mkstemp(char* pattern);
BIONIC_API int mkstemp64(char* pattern);
BIONIC_API int mkostemp(char* pattern, int flags);
BIONIC_API int mkostemp64(char* pattern, int flags);
BIONIC_API int mkstemps(char* pattern, int suffix_length);
BIONIC_API int mkstemps64(char* pattern, int suffix_length);
BIONIC_API int mkostemps(char* pattern, int suffix_length, int flags);
BIONIC_API int mkostemps64(char* pattern, int suffix_length, int flags);

#ifdef __cplusplus
}
#endif
