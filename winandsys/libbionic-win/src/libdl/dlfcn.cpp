#include "libdl/dlfcn.h"
#include "libc/android/dlext.h"
#include "winand/dl_backend.h"

#include <cstdio>
#include <atomic>
#include <climits>
#include <cstring>

namespace {

thread_local const WinAndDlBackend* backend;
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
    const auto* previous = backend;
    backend = next;
    return previous;
}

void* dlopen(const char* filename, int flags) {
    if (flags & ~supported_open_flags) {
        set_error("dlopen failed", "invalid flags");
        return nullptr;
    }
    if (!backend) {
        set_error("dlopen failed", "no guest linker on this thread");
        return nullptr;
    }
    auto* handle = backend->open(backend->context, filename, flags);
    if (!handle) set_error("dlopen failed", filename ? filename : "main program");
    return handle;
}

void* dlsym(void* handle, const char* symbol) {
    if (!backend || !symbol) {
        set_error("dlsym failed", backend ? "null symbol name" : "no guest linker on this thread");
        return nullptr;
    }
    auto* address = backend->symbol(backend->context, handle, symbol);
    if (!address) set_error("dlsym failed", symbol);
    return address;
}

int dlclose(void* handle) {
    if (backend && handle && backend->close(backend->context, handle) == 0) return 0;
    set_error("dlclose failed", backend ? "invalid handle" : "no guest linker on this thread");
    return -1;
}

char* dlerror() {
    if (!error_pending) return nullptr;
    error_pending = false;
    return error_buffer;
}

int dladdr(const void* address, Dl_info* info) {
    if (!backend || !backend->address || !address || !info) return 0;
    return backend->address(backend->context, address, info);
}

void* android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* info) {
    if (info && (info->flags & ~static_cast<uint64_t>(ANDROID_DLEXT_VALID_FLAG_BITS))) {
        set_error("android_dlopen_ext failed", "invalid extension flags");
        return nullptr;
    }
    if (info && info->flags == ANDROID_DLEXT_USE_NAMESPACE) {
        decltype(WinAndDlBackend::open_system) open = nullptr;
        if (backend && info->library_namespace) {
            if (info->library_namespace == reinterpret_cast<const android_namespace_t*>(&backend->open_system))
                open = backend->open_system;
            else if (info->library_namespace == reinterpret_cast<const android_namespace_t*>(&backend->open_art))
                open = backend->open_art;
            else if (info->library_namespace == reinterpret_cast<const android_namespace_t*>(&backend->open_conscrypt))
                open = backend->open_conscrypt;
            else if (info->library_namespace == reinterpret_cast<const android_namespace_t*>(&backend->open_statsd))
                open = backend->open_statsd;
        }
        if (!open || !filename || (flags & ~supported_open_flags)) {
            set_error("android_dlopen_ext failed", "invalid namespace request");
            return nullptr;
        }
        auto* handle = open(backend->context, filename, flags);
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
    if (callback) callback(context, nullptr);
}

void android_set_16kb_appcompat_mode(bool) {
    // Windows x64 uses 4 KiB commit pages, so 4 KiB ELF mappings need no 16 KiB fallback.
}

android_namespace_t* android_get_exported_namespace(const char* name) {
    if (!backend || !name) return nullptr;
    auto* active = const_cast<WinAndDlBackend*>(backend);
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

android_namespace_t* android_create_namespace(const char*, const char*, const char*,
                                              uint64_t, const char*, android_namespace_t*) {
    set_error("android_create_namespace failed", "guest linker namespaces are unsupported");
    return nullptr;
}

bool android_link_namespaces(android_namespace_t*, android_namespace_t*, const char*) {
    set_error("android_link_namespaces failed", "guest linker namespaces are unsupported");
    return false;
}
