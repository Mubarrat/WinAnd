#pragma once

#include <stddef.h>
#include "export.h"

#define M_PURGE (-101)
#define M_PURGE_ALL (-104)
#define M_PURGE_FAST (-105)

#ifdef __cplusplus
extern "C" {
#endif

/* Host callers use the prefixed forms to avoid replacing UCRT imports. */
BIONIC_API void* bionic_malloc(size_t size);
BIONIC_API int mallopt(int option, int value);
BIONIC_API void* bionic_calloc(size_t count, size_t size);
BIONIC_API void* bionic_realloc(void* pointer, size_t size);
BIONIC_API void bionic_free(void* pointer);
BIONIC_API void* reallocarray(void* pointer, size_t count, size_t size);
BIONIC_API size_t malloc_usable_size(const void* pointer);
BIONIC_API int posix_memalign(void** pointer, size_t alignment, size_t size);
BIONIC_API void* bionic_aligned_alloc(size_t alignment, size_t size);
BIONIC_API void* memalign(size_t alignment, size_t size);

#define BIONIC_MALLINFO_FIELDS \
    size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost
struct mallinfo { BIONIC_MALLINFO_FIELDS; };
struct mallinfo2 { BIONIC_MALLINFO_FIELDS; };
#undef BIONIC_MALLINFO_FIELDS
BIONIC_API struct mallinfo mallinfo(void);
BIONIC_API struct mallinfo2 mallinfo2(void);

#ifdef __cplusplus
}
#endif
