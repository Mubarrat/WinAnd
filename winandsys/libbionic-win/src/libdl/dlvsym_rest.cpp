#include "libdl/dlfcn.h"
#include "libc/malloc.h"

#include <cstdint>
#include <cstring>

extern "C" BIONIC_CALL void* bionic_dlvsym(void* handle, const char* symbol, const char* version) {
    (void)version;
    // No versioned-symbol backend is registered; resolve the base name so
    // guests linking versioned references still bind.
    if (!symbol) return nullptr;
    return dlsym(handle, symbol);
}

extern "C" BIONIC_CALL void* bionic_dlmalloc(size_t size) {
    return bionic_malloc(size);
}
extern "C" BIONIC_CALL void* bionic_dlmalloc_usable_size(void* pointer) {
    return reinterpret_cast<void*>(malloc_usable_size(pointer));
}
extern "C" BIONIC_CALL int bionic_dlmalloc_trim(size_t pad) {
    (void)pad;
    return mallopt(M_PURGE, 0) ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_dlmalloc_inspect_all(void* handler, void* arg) {
    (void)handler; (void)arg;
    return 0;
}
