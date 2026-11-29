#pragma once
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API uint64_t android_fdsan_get_owner_tag(int fd);
BIONIC_API uint64_t android_fdsan_create_owner_tag(int type, uint64_t value);
BIONIC_API uint8_t android_fdsan_get_tag_type(uint64_t tag);
BIONIC_API uint64_t android_fdsan_get_tag_value(uint64_t tag);
BIONIC_API int android_fdsan_close_with_tag(int fd, uint64_t tag);
BIONIC_API void android_fdsan_exchange_owner_tag(int fd, uint64_t expected, uint64_t replacement);
#ifdef __cplusplus
}
#endif
