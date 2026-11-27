#pragma once

#include "export.h"

#define RTLD_LOCAL 0
#define RTLD_LAZY 1
#define RTLD_NOW 2
#define RTLD_NOLOAD 4
#define RTLD_GLOBAL 0x100
#define RTLD_NODELETE 0x1000
#define RTLD_DEFAULT ((void*)0)
#define RTLD_NEXT ((void*)-1)

typedef struct {
    const char* dli_fname;
    void* dli_fbase;
    const char* dli_sname;
    void* dli_saddr;
} Dl_info, Dl_info_t;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API void* dlopen(const char* filename, int flags);
BIONIC_API void* dlsym(void* handle, const char* symbol);
BIONIC_API int dlclose(void* handle);
BIONIC_API char* dlerror(void);
BIONIC_API int dladdr(const void* address, Dl_info* info);

#ifdef __cplusplus
}
#endif
