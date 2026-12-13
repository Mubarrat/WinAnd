#pragma once
/* WinAnd assert.h: forwards to the exported __assert2 entry point. */
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((noreturn)) void __assert(const char* file, int line, const char* msg);
__attribute__((noreturn)) void __assert2(const char* file, int line, const char* function, const char* msg);
#ifdef __cplusplus
}
#endif
#undef assert
#ifdef NDEBUG
#define assert(...) ((void)0)
#else
#define assert(expr) \
    ((expr) ? (void)0 : __assert2(__FILE__, __LINE__, __PRETTY_FUNCTION__, #expr))
#endif
