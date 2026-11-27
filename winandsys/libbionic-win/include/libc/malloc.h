#pragma once

#include <stddef.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Host callers use the prefixed forms to avoid replacing UCRT imports. */
BIONIC_API void* bionic_malloc(size_t size);
BIONIC_API void* bionic_calloc(size_t count, size_t size);
BIONIC_API void* bionic_realloc(void* pointer, size_t size);
BIONIC_API void bionic_free(void* pointer);
BIONIC_API void* reallocarray(void* pointer, size_t count, size_t size);
BIONIC_API size_t malloc_usable_size(const void* pointer);
BIONIC_API int posix_memalign(void** pointer, size_t alignment, size_t size);
BIONIC_API void* bionic_aligned_alloc(size_t alignment, size_t size);
BIONIC_API void* memalign(size_t alignment, size_t size);

#ifdef __cplusplus
}
#endif
