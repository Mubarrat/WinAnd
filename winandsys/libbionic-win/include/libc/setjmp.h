#pragma once

#include <stdint.h>
#include "export.h"

typedef int64_t bionic_jmp_buf[11];
typedef int64_t bionic_sigjmp_buf[12];

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API __attribute__((returns_twice)) int bionic_setjmp(bionic_jmp_buf);
BIONIC_API __attribute__((returns_twice)) int bionic__setjmp(bionic_jmp_buf);
BIONIC_API __attribute__((returns_twice)) int bionic_sigsetjmp(bionic_sigjmp_buf, int);
BIONIC_API __attribute__((noreturn)) void bionic_longjmp(bionic_jmp_buf, int);
#ifdef __cplusplus
}
#endif
