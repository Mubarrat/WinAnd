#pragma once

#include "angle_egl_bridge.h"
#include "elf_image.h"

#include <Windows.h>

#include <span>
#include <string>
#include <string_view>

namespace winand::runtime {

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
        const std::string name(symbol);
        if (const auto address = GetProcAddress(bionic, name.c_str()))
            return reinterpret_cast<void*>(address);
    }
    return graphics_bridge ? graphics_bridge->ResolveGuestSymbol(symbol) : nullptr;
}

} // namespace winand::runtime
