#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

struct winand_image_segment {
    uintptr_t start;
    uintptr_t end;
    uint64_t offset;
};

struct winand_guest_image_code_range {
    const void* guest_entry;
    size_t code_size;
};

BIONIC_API int winand_register_image(const void* base, const char* path,
    const struct winand_image_segment* segments, size_t count);
BIONIC_API int winand_register_guest_image_code_range(const void* image_base,
    const void* guest_entry, size_t code_size);
BIONIC_API int winand_register_guest_image_code_ranges(const void* image_base,
    const struct winand_guest_image_code_range* ranges, size_t count);
BIONIC_API void winand_unregister_image(const void* base);
BIONIC_API int winand_register_phdrs(const void* base, const char* path, const void* headers,
    uint16_t count, uint64_t tls_module, void* cfi_check);
BIONIC_API void winand_unregister_phdrs(const void* base);

#ifdef __cplusplus
}
#endif
