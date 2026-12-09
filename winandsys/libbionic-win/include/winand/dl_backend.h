#pragma once

#include "libdl/dlfcn.h"
#include "libc/android/dlext.h"

// The callbacks use the Windows ABI. The public libdl exports use the guest ABI.
struct WinAndDlBackend {
    void* context;
    void* (*open)(void*, const char*, int) noexcept;
    void* (*symbol)(void*, void*, const char*) noexcept;
    int (*close)(void*, void*) noexcept;
    int (*address)(void*, const void*, Dl_info*) noexcept;
    void* (*open_system)(void*, const char*, int) noexcept = nullptr;
    void* (*open_art)(void*, const char*, int) noexcept = nullptr;
    void* (*open_conscrypt)(void*, const char*, int) noexcept = nullptr;
    void* (*open_statsd)(void*, const char*, int) noexcept = nullptr;
    android_namespace_t* (*create_namespace)(void*, const char*, const char*, const char*,
        uint64_t, const char*, android_namespace_t*) noexcept = nullptr;
    bool (*link_namespaces)(void*, android_namespace_t*, android_namespace_t*,
        const char*) noexcept = nullptr;
    void* (*open_namespace)(void*, android_namespace_t*, const char*, int,
        uint64_t) noexcept = nullptr;
};

extern "C" BIONIC_API const WinAndDlBackend* winand_set_dl_backend(const WinAndDlBackend* backend);
