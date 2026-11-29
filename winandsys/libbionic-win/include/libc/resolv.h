#pragma once

#include <stddef.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int __b64_ntop(const unsigned char* source, size_t size, char* destination,
                         size_t capacity);
BIONIC_API int bionic_res_mkquery(int operation, const char* domain, int rr_class, int rr_type,
                                 const unsigned char* data, int data_length,
                                 const unsigned char* new_record, unsigned char* buffer,
                                 int buffer_length);
#define b64_ntop __b64_ntop
#define res_mkquery bionic_res_mkquery

#ifdef __cplusplus
}
#endif
