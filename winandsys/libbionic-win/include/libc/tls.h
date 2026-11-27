#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

struct bionic_tls_index {
    uint64_t module;
    uint64_t offset;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API uint64_t winand_tls_register(const void* initialization, size_t initialized_size,
                                      size_t total_size, size_t alignment);
BIONIC_API void winand_tls_unregister(uint64_t module);
BIONIC_API void* winand_tls_peek(uint64_t module);
BIONIC_API void* __tls_get_addr(const struct bionic_tls_index* index);

#ifdef __cplusplus
}
#endif
