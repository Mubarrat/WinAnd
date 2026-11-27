#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_FAILED ((void*)-1)
#define MS_ASYNC 1
#define MS_INVALIDATE 2
#define MS_SYNC 4

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API void* mmap(void* address, size_t length, int protection, int flags, int fd, int64_t offset);
BIONIC_API void* mmap64(void* address, size_t length, int protection, int flags, int fd, int64_t offset);
BIONIC_API int munmap(void* address, size_t length);
BIONIC_API int mprotect(void* address, size_t length, int protection);
BIONIC_API int msync(void* address, size_t length, int flags);
BIONIC_API int mlock(const void* address, size_t length);
BIONIC_API int munlock(const void* address, size_t length);
BIONIC_API int mincore(void* address, size_t length, unsigned char* residency);

#ifdef __cplusplus
}
#endif
