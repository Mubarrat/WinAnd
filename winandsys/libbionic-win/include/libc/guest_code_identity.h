#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

typedef struct winand_guest_code_identity {
    uint64_t object_id;
    uint64_t backing_offset;
    uint64_t object_generation;
} winand_guest_code_identity;

#ifdef __cplusplus
extern "C" {
#endif

// Returns the backing identity and shared object generation for a published,
// executable range contained in one WinAnd-managed mapping. Returns -1 and
// sets errno when the range is invalid, unpublished, or crosses a mapping
// boundary. The output is zeroed on failure.
BIONIC_API int winand_guest_jit_query(const void* code, size_t length,
                                      winand_guest_code_identity* identity);

#ifdef __cplusplus
}
#endif
