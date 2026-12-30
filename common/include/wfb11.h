#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace winand::wfb {

inline constexpr std::uint32_t kMagic = 0x31424657;
inline constexpr std::uint16_t kVersion = 11;
inline constexpr std::uint64_t kSlabAlignment = 0x10000;
inline constexpr std::uint64_t kMetadataBase = 0x0000020000000000;
// Leave 64 MiB for indexed metadata; the staged framework's symbol and
// precompiled unwind records alone do not fit in the original 16 MiB.
inline constexpr std::uint64_t kSourceBase = 0x0000020004000000;
inline constexpr std::uint64_t kShadowBase = 0x0000020081000000;
inline constexpr std::uint64_t kInitializedBase = 0x0000020101000000;
inline constexpr std::uint64_t kHostTableBase = 0x0000020141000000;
inline constexpr std::uint64_t kAppArenaBase = 0x0000021000000000;

using Digest = std::array<std::uint8_t, 32>;

enum class WfbFlags : std::uint64_t {
    HasPreInitDataBss = 1ull << 0,
    HasPreRelocatedBoot = 1ull << 1,
    HasPreZygoteVmHeap = 1ull << 2,
    HasBakedWugeShadows = 1ull << 3,
    AcgCompatible = 1ull << 4,
};

struct WfbSectionSpan {
    std::uint64_t file_offset;
    std::uint64_t file_size;
    std::uint64_t target_va;
    std::uint64_t virtual_size;
    std::uint32_t win32_protect;
    std::uint32_t reserved;
};

// Fixed little-endian x64 wire layout. The digest treats its own bytes as zero.
struct alignas(64) WfbHeaderV11 {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t header_size;
    std::uint64_t flags;
    std::uint64_t wuge_policy_version;
    std::uint64_t translator_version;
    Digest aosp_build_sha256;
    Digest bundle_content_sha256;
    Digest bionic_abi_sha256;

    WfbSectionSpan metadata_ro;
    WfbSectionSpan guest_source_ro;
    WfbSectionSpan wuge_shadow_rx;
    WfbSectionSpan initialized_cow;
    WfbSectionSpan host_got_cow;

    std::uint64_t image_table_va;
    std::uint32_t image_count;
    std::uint32_t tls_module_count;
    std::uint64_t phdr_table_va;
    std::uint32_t phdr_count;
    std::uint32_t reserved0;
    std::uint64_t symbol_hash_buckets_va;
    std::uint32_t symbol_bucket_count;
    std::uint32_t symbol_entry_count;

    std::uint64_t wuge_ranges_va;
    std::uint32_t wuge_range_count;
    std::uint32_t wuge_pc_map_count;
    std::uint64_t wuge_pc_map_va;
    std::uint64_t wuge_syscall_traps_va;
    std::uint32_t wuge_syscall_trap_count;
    std::uint32_t cfg_target_count;
    std::uint64_t cfg_targets_va;

    std::uint64_t art_java_vm_va;
    std::uint64_t art_runtime_instance_va;
    std::uint64_t boot_image_begin_va;
    std::uint64_t boot_image_size;
    std::uint64_t boot_oat_begin_va;
    std::uint64_t boot_oat_size;
    std::uint64_t post_zygote_resume_pc;
    std::uint64_t activity_thread_main_pc;
    std::array<std::uint8_t, 24> reserved_tail;
};

static_assert(sizeof(WfbSectionSpan) == 40);
static_assert(sizeof(WfbHeaderV11) == 512);
static_assert(offsetof(WfbHeaderV11, bundle_content_sha256) == 64);
static_assert(offsetof(WfbHeaderV11, metadata_ro) == 128);
static_assert(offsetof(WfbHeaderV11, image_table_va) == 328);
static_assert(offsetof(WfbHeaderV11, art_java_vm_va) == 424);
static_assert(offsetof(WfbHeaderV11, reserved_tail) == 488);

// Checks the header, backing ranges, and file digest. This does not establish
// provenance, inspect variable record contents, or grant executable admission.
bool ValidateWfb11Envelope(std::span<const char> file, WfbHeaderV11& header,
                          std::wstring& error);

// Serializes prepared slabs in header order. The metadata input starts just
// after the header. The caller supplies the metadata pointers, counts, flags,
// and identities. This function fills the format fields and slab directory,
// then validates and seals the resulting file before publishing it.
bool WriteWfb11Slabs(const std::filesystem::path& path, WfbHeaderV11 header,
                    const std::array<std::span<const char>, 5>& payloads,
                    std::wstring& error);

// Owns the validated, fixed-address data views and keeps the backing file
// open without write sharing. The shadow slab is read-only. These views
// carry no WUGE admission or ART image-space registration.
class Wfb11DataViews {
public:
    Wfb11DataViews() = default;
    ~Wfb11DataViews();
    Wfb11DataViews(const Wfb11DataViews&) = delete;
    Wfb11DataViews& operator=(const Wfb11DataViews&) = delete;

    bool Open(const std::filesystem::path& path, std::wstring& error);
    void Close() noexcept;
    const WfbHeaderV11& header() const noexcept { return header_; }
    // Borrowed file-backed bytes. Valid until Close or a subsequent Open.
    std::span<const char> BootArt() const noexcept;
    std::span<const char> BootOat() const noexcept;

private:
    WfbHeaderV11 header_{};
    std::array<void*, 5> views_{};
    void* file_ = nullptr;
};

bool CheckWfb11DataMappings(const std::filesystem::path& path, std::wstring& error);

Digest ComputeWfb11ContentDigest(std::span<const char> file);

} // namespace winand::wfb
