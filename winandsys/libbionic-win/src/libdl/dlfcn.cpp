#include "libdl/dlfcn.h"
#include "libc/android/dlext.h"
#include "libc/guest_callback.h"
#include "winand/dl_backend.h"

#include <cstdio>
#include <atomic>
#include <climits>
#include <cstring>

namespace {

std::atomic<const WinAndDlBackend*> backend;
thread_local char error_buffer[512];
thread_local bool error_pending;
std::atomic<int> target_sdk{INT_MAX};
constexpr int supported_open_flags = RTLD_LAZY | RTLD_NOW | RTLD_NOLOAD | RTLD_GLOBAL | RTLD_NODELETE;

void set_error(const char* operation, const char* detail) {
    std::snprintf(error_buffer, sizeof(error_buffer), "%s: %s", operation, detail);
    error_pending = true;
}

} // namespace

const WinAndDlBackend* winand_set_dl_backend(const WinAndDlBackend* next) {
    return backend.exchange(next, std::memory_order_acq_rel);
}

void* dlopen(const char* filename, int flags) {
    if (flags & ~supported_open_flags) {
        set_error("dlopen failed", "invalid flags");
        return nullptr;
    }
    const auto* active = backend.load(std::memory_order_acquire);
    if (!active) {
        set_error("dlopen failed", "no active guest linker");
        return nullptr;
    }
    auto* handle = active->open(active->context, filename, flags);
    if (!handle) set_error("dlopen failed", filename ? filename : "main program");
    return handle;
}

void* dlsym(void* handle, const char* symbol) {
    const auto* active = backend.load(std::memory_order_acquire);
    if (!active || !symbol) {
        set_error("dlsym failed", active ? "null symbol name" : "no active guest linker");
        return nullptr;
    }
    auto* address = active->symbol(active->context, handle, symbol);
    if (!address || bionic::register_guest_dynamic_import(address) < 0) {
        set_error("dlsym failed", symbol);
        return nullptr;
    }
    return address;
}

int dlclose(void* handle) {
    const auto* active = backend.load(std::memory_order_acquire);
    if (active && handle && active->close(active->context, handle) == 0) return 0;
    set_error("dlclose failed", active ? "invalid handle" : "no active guest linker");
    return -1;
}

char* dlerror() {
    if (!error_pending) return nullptr;
    error_pending = false;
    return error_buffer;
}

int dladdr(const void* address, Dl_info* info) {
    const auto* active = backend.load(std::memory_order_acquire);
    if (!active || !active->address || !address || !info) return 0;
    return active->address(active->context, address, info);
}

void* android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* info) {
    if (info && (info->flags & ~static_cast<uint64_t>(ANDROID_DLEXT_VALID_FLAG_BITS))) {
        set_error("android_dlopen_ext failed", "invalid extension flags");
        return nullptr;
    }
    if (info && (info->flags & ANDROID_DLEXT_USE_NAMESPACE)) {
        const auto* active = backend.load(std::memory_order_acquire);
        constexpr uint64_t namespace_flags = ANDROID_DLEXT_USE_NAMESPACE |
            ANDROID_DLEXT_FORCE_LOAD;
        if (!active || !active->open_namespace || !info->library_namespace || !filename ||
            (info->flags & ~namespace_flags) ||
            (flags & ~supported_open_flags)) {
            set_error("android_dlopen_ext failed", "invalid namespace request");
            return nullptr;
        }
        auto* handle = active->open_namespace(
            active->context, info->library_namespace, filename, flags, info->flags);
        if (!handle) set_error("android_dlopen_ext failed", filename);
        return handle;
    }
    if (info && info->flags == ANDROID_DLEXT_FORCE_LOAD) {
        const auto* active = backend.load(std::memory_order_acquire);
        if (!active || !active->open_namespace || !filename ||
            (flags & ~supported_open_flags)) {
            set_error("android_dlopen_ext failed", "invalid force-load request");
            return nullptr;
        }
        auto* handle = active->open_namespace(
            active->context, nullptr, filename, flags, info->flags);
        if (!handle) set_error("android_dlopen_ext failed", filename);
        return handle;
    }
    if (info && info->flags) {
        set_error("android_dlopen_ext failed", "extension flags are unsupported");
        return nullptr;
    }
    return dlopen(filename, flags);
}

void android_get_LD_LIBRARY_PATH(char* buffer, size_t size) {
    if (buffer && size)
        std::snprintf(buffer, size, "%s", "/system/lib64:/vendor/lib64");
}

void android_set_application_target_sdk_version(int target) {
    target_sdk.store(target ? target : INT_MAX, std::memory_order_relaxed);
}

int android_get_application_target_sdk_version() {
    return target_sdk.load(std::memory_order_relaxed);
}

void android_dlwarning(void* context, bionic_dlwarning_callback callback) {
    // WinAnd has no advisory linker warnings. Errors are reported by dlerror.
    if (callback) (void)winand_invoke_guest_callback(callback, context, nullptr);
}

void android_set_16kb_appcompat_mode(bool) {
    // Windows x64 uses 4 KiB commit pages, so 4 KiB ELF mappings need no 16 KiB fallback.
}

android_namespace_t* android_get_exported_namespace(const char* name) {
    const auto* current = backend.load(std::memory_order_acquire);
    if (!current || !name) return nullptr;
    auto* active = const_cast<WinAndDlBackend*>(current);
    if (active->open_system && std::strcmp(name, "system") == 0)
        return reinterpret_cast<android_namespace_t*>(&active->open_system);
    if (active->open_art && std::strcmp(name, "com_android_art") == 0)
        return reinterpret_cast<android_namespace_t*>(&active->open_art);
    if (active->open_conscrypt && std::strcmp(name, "com_android_conscrypt") == 0)
        return reinterpret_cast<android_namespace_t*>(&active->open_conscrypt);
    if (active->open_statsd && std::strcmp(name, "com_android_os_statsd") == 0)
        return reinterpret_cast<android_namespace_t*>(&active->open_statsd);
    return nullptr;
}

android_namespace_t* android_create_namespace(const char* name, const char* library_path,
                                              const char* default_path, uint64_t type,
                                              const char* permitted_path,
                                              android_namespace_t* parent) {
    const auto* active = backend.load(std::memory_order_acquire);
    if (!active || !active->create_namespace || !name || !*name) {
        set_error("android_create_namespace failed", "invalid namespace arguments");
        return nullptr;
    }
    auto* result = active->create_namespace(active->context, name, library_path,
        default_path, type, permitted_path, parent);
    if (!result) set_error("android_create_namespace failed", name);
    return result;
}

bool android_link_namespaces(android_namespace_t* from, android_namespace_t* to,
                             const char* sonames) {
    const auto* active = backend.load(std::memory_order_acquire);
    if (!active || !active->link_namespaces || !from || !to || !sonames || !*sonames) {
        set_error("android_link_namespaces failed", "invalid namespace link");
        return false;
    }
    if (active->link_namespaces(active->context, from, to, sonames)) return true;
    set_error("android_link_namespaces failed", sonames);
    return false;
}
