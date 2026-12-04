#pragma once

#include "libdl/dlfcn.h"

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
};

extern "C" BIONIC_API const WinAndDlBackend* winand_set_dl_backend(const WinAndDlBackend* backend);
