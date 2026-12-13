#pragma once

#include "elf_image.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::elf {

using SnapshotCapture = Image::SnapshotCapture;
using SnapshotFixup = Image::SnapshotFixup;
using SnapshotFixupKind = Image::SnapshotFixupKind;

// Canonical framework bundle: a deterministic, verifiable snapshot of guest
// ELF images after relocation and prepared patching, taken before any
// initializer runs. Images areassigned canonical 64 KiB-aligned offsets in
// a single guest virtual arena; a restore that lands at the canonical base
// needs no guest-to-guest relocation work. Process-local values (host
// import addresses, TLS index/slot displacements, fused-syscall dispatcher
// address, TLS module IDs, VEH trap registrations) are rebound at restore
// from the recorded fixup table.
inline constexpr std::uint64_t kBundleCanonicalBase = 0x00000200'00000000ULL;
// App bundle arena is disjoint from and above the framework arena.
inline constexpr std::uint64_t kAppBundleCanonicalBase = 0x00000210'00000000ULL;
inline constexpr std::uint64_t kBundleSlotQuantum = 512ULL * 1024 * 1024;

struct BundleImage {
    std::string name;                 // staged file name, e.g. libart.so
    std::string guest_path;           // /apex/... or /system/... or /mnt/...
    std::array<unsigned char, 32> original_sha256{};
    std::array<unsigned char, 32> snapshot_sha256{};  // over segment_bytes
    std::uint64_t canonical_offset = 0;
    std::uint64_t tls_module_id = 0;  // frozen; 0 = no TLS
    std::vector<std::string> dependencies;  // DT_NEEDED names, in order
    bool uses_bionic = false;  // recorded at capture (libbionic-win fallback)
    SnapshotCapture capture;
    // Reader-side payload location in the mapping (valid while bundle open).
    std::uint64_t payload_offset = 0;
    std::uint64_t payload_size = 0;
    bool materialized = true;  // writer-side images are already materialized
};

struct BundleData {
    std::uint64_t canonical_base = kBundleCanonicalBase;
    std::uint64_t arena_size = 0;
    std::vector<BundleImage> images;  // manifest order = load order
};

// Serializes images (already captured at their canonical offsets) into the
// bundle file at output_path. Payloads are 64 KiB-aligned. Returns false and
// sets error on failure.
bool WriteFrameworkBundle(const BundleData& bundle,
                          const std::filesystem::path& output_path,
                          std::wstring& error);

// Memory-mapped read-only bundle. Verification (manifest hash, per-image
// snapshot hash) happens on Open; payload spans point into the mapping and
// stay valid until Close.
class FrameworkBundle {
public:
    FrameworkBundle() = default;
    ~FrameworkBundle();
    FrameworkBundle(const FrameworkBundle&) = delete;
    FrameworkBundle& operator=(const FrameworkBundle&) = delete;

    bool Open(const std::filesystem::path& path, std::wstring& error);
    // Maps [offset, offset+size) of a file (e.g. a WINANDAB section inside
    // the host executable overlay) and verifies it as a bundle.
    bool OpenRange(const std::filesystem::path& path, std::uint64_t offset,
                   std::uint64_t size, std::wstring& error);
    // Verifies one image's payload hash and copies it into the image's
    // capture. Called lazily by the restore path so Open stays fast on
    // large bundles; the manifest hash is still verified at Open.
    bool Materialize(BundleImage& image, std::wstring& error);
    void Close() noexcept;
    bool IsOpen() const noexcept { return view_ != nullptr; }
    const BundleData& data() const noexcept { return data_; }
    const BundleImage* Find(std::string_view name) const noexcept;
    BundleImage* Find(std::string_view name) noexcept;

private:
    bool ParseView(std::wstring& error);
    void* file_ = nullptr;
    void* mapping_ = nullptr;
    const unsigned char* map_base_ = nullptr;  // exact pointer to pass UnmapViewOfFile
    const unsigned char* view_ = nullptr;
    std::size_t view_size_ = 0;
    BundleData data_;
};

// SHA-256 of a byte span (BCrypt), lowercase hex not needed by callers.
std::array<unsigned char, 32> BundleSha256(std::span<const char> bytes);

} // namespace winand::elf
