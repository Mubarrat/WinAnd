#pragma once

#include <stddef.h>
#include <stdint.h>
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
typedef void (BIONIC_CALL *bionic_malloc_iterate_callback)(uintptr_t, size_t, void*);
BIONIC_API int malloc_iterate(uintptr_t base, size_t size,
    bionic_malloc_iterate_callback callback, void* argument);
BIONIC_API void malloc_disable(void);
BIONIC_API void malloc_enable(void);
BIONIC_API int64_t malloc_backtrace(void* pointer, uintptr_t* frames, size_t count);

#define BIONIC_MALLINFO_FIELDS \
    size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost
struct mallinfo { BIONIC_MALLINFO_FIELDS; };
struct mallinfo2 { BIONIC_MALLINFO_FIELDS; };
#undef BIONIC_MALLINFO_FIELDS
BIONIC_API struct mallinfo mallinfo(void);
BIONIC_API struct mallinfo2 mallinfo2(void);
struct bionic_stream;
BIONIC_API int malloc_info(int options, struct bionic_stream* stream);

#ifdef __cplusplus
}
#endif
