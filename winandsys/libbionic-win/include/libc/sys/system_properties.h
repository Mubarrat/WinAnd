#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "export.h"
#include "libc/time.h"

#define PROP_NAME_MAX 32
#define PROP_VALUE_MAX 92

typedef struct prop_info prop_info;

#ifdef __cplusplus
extern "C" {
#endif

typedef void (BIONIC_CALL *winand_property_callback)(void*, const char*, const char*, uint32_t);
typedef void (BIONIC_CALL *bionic_property_visitor)(const prop_info*, void*);
BIONIC_API int __system_properties_init(void);
BIONIC_API int __system_property_foreach(bionic_property_visitor callback, void* cookie);

BIONIC_API int __system_property_set(const char* name, const char* value);
BIONIC_API const prop_info* __system_property_find(const char* name);
BIONIC_API int __system_property_get(const char* name, char* value);
BIONIC_API int __system_property_read(const prop_info* property, char* name, char* value);
BIONIC_API void __system_property_read_callback(const prop_info* property,
    winand_property_callback callback, void* cookie);
BIONIC_API uint32_t __system_property_serial(const prop_info* property);
BIONIC_API uint32_t __system_property_area_serial(void);
BIONIC_API int __system_properties_zygote_reload(void);
BIONIC_API bool __system_property_wait(const prop_info* property, uint32_t old_serial,
    uint32_t* new_serial, const struct bionic_timespec* timeout);
BIONIC_API int winand_property_seed(const char* name, const char* value);

#ifdef __cplusplus
}
#endif
