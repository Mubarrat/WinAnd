#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace winand::runtime {

class JavaVmSession;

struct SoftwareFrame {
    const std::uint32_t* pixels = nullptr;
    std::uint64_t byte_count = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t row_bytes = 0;
};

class ArtSoftwareRenderer final {
public:
    ArtSoftwareRenderer() = default;
    ~ArtSoftwareRenderer() = default;
    ArtSoftwareRenderer(const ArtSoftwareRenderer&) = delete;
    ArtSoftwareRenderer& operator=(const ArtSoftwareRenderer&) = delete;

    bool Render(JavaVmSession& vm, std::uint32_t width, std::uint32_t height,
                SoftwareFrame& frame, std::wstring& error);
    void Reset(JavaVmSession& vm) noexcept;
    void ReleaseSurface(JavaVmSession& vm) noexcept;
    // On success, drawn_width/drawn_height receive the size actually
    // rendered (may differ from the requested size while a resize drag
    // is still settling; see Draw()).
    bool DrawHardware(JavaVmSession& vm, std::uint32_t width, std::uint32_t height,
                      std::uint32_t& drawn_width, std::uint32_t& drawn_height,
                      std::wstring& error);

private:
    bool AttachDecorView(JavaVmSession& vm, void* decor_view,
                         std::wstring& error);
    bool CacheDecorView(JavaVmSession& vm, std::wstring& error);
    bool Resize(JavaVmSession& vm, std::uint32_t width, std::uint32_t height,
                std::wstring& error);

    bool Draw(JavaVmSession& vm, std::uint32_t width, std::uint32_t height,
              SoftwareFrame& frame, std::wstring& error, bool hardware);
    void* surface_ = nullptr;
    void* surface_texture_ = nullptr;
    std::uint32_t surface_width_ = 0;
    std::uint32_t surface_height_ = 0;
    void* view_root_ = nullptr;
    void* decor_view_ = nullptr;
    void* bitmap_ = nullptr;
    void* canvas_ = nullptr;
    void* pixels_array_ = nullptr;
    // DirectByteBuffer global reference plus its validated native address.
    // When set, Bitmap.copyPixelsToBuffer writes straight into this reused
    // native storage; otherwise the legacy int[] path is used.
    void* pixel_buffer_ = nullptr;
    std::uint32_t* direct_pixels_ = nullptr;
    // Frames remaining for direct-path pixel validation against the legacy
    // path; -1 once validated, 0 once rejected (fast path disabled).
    int direct_validation_frames_ = -1;
    std::vector<std::uint32_t> pixels_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint64_t activity_generation_ = 0;
    bool attached_ = false;
    bool allocator_preinit_disabled_ = false;
};

} // namespace winand::runtime
