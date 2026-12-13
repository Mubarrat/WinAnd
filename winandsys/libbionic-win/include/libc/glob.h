#pragma once
/* WinAnd glob declarations. glob_t matches the AOSP/BSD layout. */
#include <stddef.h>
#include "libc/sys/stat.h"
#include "export.h"
struct dirent;
typedef struct {
    size_t gl_pathc;
    size_t gl_matchc;
    size_t gl_offs;
    int gl_flags;
    char** gl_pathv;
    int (*gl_errfunc)(const char* path, int err);
    void (*gl_closedir)(void* dirp);
    struct dirent* (*gl_readdir)(void* dirp);
    void* (*gl_opendir)(const char* path);
    int (*gl_lstat)(const char* path, struct stat* buf);
    int (*gl_stat)(const char* path, struct stat* buf);
} bionic_glob_t;
#define GLOB_APPEND 0x0001
#define GLOB_DOOFFS 0x0002
#define GLOB_ERR 0x0004
#define GLOB_MARK 0x0008
#define GLOB_NOCHECK 0x0010
#define GLOB_NOSORT 0x0020
#define GLOB_NOESCAPE 0x0040
#define GLOB_BRACE 0x0080
#define GLOB_MAGCHAR 0x0100
#define GLOB_ALTDIRFUNC 0x0200
#define GLOB_TILDE 0x0400
#define GLOB_GLOBSTAR 0x1000
#define GLOB_ABORTED (-2)
#define GLOB_NOMATCH (-3)
#define GLOB_NOSPACE (-4)
#define GLOB_NOSYS (-5)
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_glob(const char* pattern, int flags, int (*errfunc)(const char*, int), bionic_glob_t* result);
BIONIC_API void bionic_globfree(bionic_glob_t* result);
#ifdef __cplusplus
}
#endif
