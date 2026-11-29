#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "export.h"

enum {
    ANDROID_DLEXT_RESERVED_ADDRESS = 0x1,
    ANDROID_DLEXT_RESERVED_ADDRESS_HINT = 0x2,
    ANDROID_DLEXT_WRITE_RELRO = 0x4,
    ANDROID_DLEXT_USE_RELRO = 0x8,
    ANDROID_DLEXT_USE_LIBRARY_FD = 0x10,
    ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET = 0x20,
    ANDROID_DLEXT_FORCE_LOAD = 0x40,
    ANDROID_DLEXT_USE_NAMESPACE = 0x200,
    ANDROID_DLEXT_RESERVED_ADDRESS_RECURSIVE = 0x400,
    ANDROID_DLEXT_VALID_FLAG_BITS = 0x67f,
};

struct android_namespace_t;

typedef struct {
    uint64_t flags;
    void* reserved_addr;
    size_t reserved_size;
    int relro_fd;
    int library_fd;
    int64_t library_fd_offset;
    struct android_namespace_t* library_namespace;
} android_dlextinfo;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API void* android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* info);
BIONIC_API void android_get_LD_LIBRARY_PATH(char* buffer, size_t size);
BIONIC_API void android_set_application_target_sdk_version(int target);
BIONIC_API int android_get_application_target_sdk_version(void);
typedef void (BIONIC_CALL *bionic_dlwarning_callback)(void*, const char*);
BIONIC_API void android_dlwarning(void* context, bionic_dlwarning_callback callback);
BIONIC_API void android_set_16kb_appcompat_mode(bool enable);
BIONIC_API struct android_namespace_t* android_get_exported_namespace(const char* name);
BIONIC_API struct android_namespace_t* android_create_namespace(const char* name,
    const char* library_path, const char* default_path, uint64_t type,
    const char* permitted_path, struct android_namespace_t* parent);
BIONIC_API bool android_link_namespaces(struct android_namespace_t* from,
    struct android_namespace_t* to, const char* sonames);

#ifdef __cplusplus
}
#endif
