#pragma once

#include "angle_egl_bridge.h"
#include "elf_image.h"

#include <Windows.h>

#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace winand::runtime {

namespace detail {
struct TransparentStringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }
};
// Process-wide cache for bionic export lookups. The bionic leg of
// resolution is scope-independent (same HMODULE for the process), so
// caching GetProcAddress results by name is exact. Eager bundle restore
// resolves ~36k distinct symbols; without this each image repeats the
// GetProcAddress syscall-adjacent lookup per fixup.
inline std::shared_mutex& BionicResolutionCacheMutex() {
    static std::shared_mutex mutex;
    return mutex;
}
inline std::unordered_map<std::string, void*, TransparentStringHash,
                          std::equal_to<>>& BionicResolutionCache() {
    static std::unordered_map<std::string, void*, TransparentStringHash,
                              std::equal_to<>> cache;
    return cache;
}
inline void* ResolveBionicExport(HMODULE bionic, std::string_view symbol) {
    {
        const std::shared_lock lock(BionicResolutionCacheMutex());
        if (const auto entry = BionicResolutionCache().find(symbol);
            entry != BionicResolutionCache().end())
            return entry->second;
    }
    const std::string name(symbol);
    void* target = reinterpret_cast<void*>(GetProcAddress(bionic, name.c_str()));
    {
        const std::lock_guard lock(BionicResolutionCacheMutex());
        BionicResolutionCache().emplace(name, target);
    }
    return target;
}
} // namespace detail

inline bool ShouldUseAngleProviderForImporter(std::string_view importer,
                                              bool gpu_provider_enabled) noexcept {
    return gpu_provider_enabled && importer == "libhwui.so";
}

inline bool IsGraphicsApiSymbol(std::string_view symbol) noexcept {
    return symbol == "_Z13eglBeginFramePvS_" || symbol.starts_with("egl") || symbol.starts_with("gl");
}

// Preserve normal guest dependency and Bionic precedence. In an explicitly
// enabled GPU session, libhwui's EGL/GLES imports use only typed ANGLE wrappers;
// an unsupported graphics import fails instead of mixing providers.
inline void* ResolveArtGuestSymbol(std::string_view symbol,
    std::span<const winand::elf::Image* const> dependencies,
    bool uses_bionic, HMODULE bionic, AngleEglBridge* graphics_bridge,
    bool angle_graphics_importer = false) {
    if (angle_graphics_importer && IsGraphicsApiSymbol(symbol)) {
        return graphics_bridge ? graphics_bridge->ResolveGuestSymbol(symbol) : nullptr;
    }
    for (const auto* dependency : dependencies) {
        if (auto* address = dependency->FindSymbol(symbol)) return address;
    }
    if (uses_bionic && bionic) {
        if (void* address = detail::ResolveBionicExport(bionic, symbol))
            return address;
    }
    return graphics_bridge ? graphics_bridge->ResolveGuestSymbol(symbol) : nullptr;
}

} // namespace winand::runtime
