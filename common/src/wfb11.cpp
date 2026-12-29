#include "wfb11.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace winand::wfb {
namespace {

constexpr auto Flag(WfbFlags flag) { return static_cast<std::uint64_t>(flag); }
constexpr auto kKnownFlags = Flag(WfbFlags::HasPreInitDataBss) |
    Flag(WfbFlags::HasPreRelocatedBoot) | Flag(WfbFlags::HasPreZygoteVmHeap) |
    Flag(WfbFlags::HasBakedWugeShadows) | Flag(WfbFlags::AcgCompatible);

bool Contains(const WfbSectionSpan& section, std::uint64_t address,
              std::uint64_t size) {
    if (!size || address < section.target_va) return false;
    const auto offset = address - section.target_va;
    return offset <= section.file_size && size <= section.file_size - offset;
}

bool OptionalRange(const WfbSectionSpan& section, std::uint64_t address,
                   std::uint64_t size, std::uint64_t alignment) {
    if (!size) return !address;
    return address % alignment == 0 && Contains(section, address, size);
}

bool IsZero(const auto& bytes) {
    return std::ranges::all_of(bytes, [](auto byte) { return byte == 0; });
}

void ValidateEnvelope(std::span<const char> file, const WfbHeaderV11& header) {
    if (header.magic != kMagic || header.version != kVersion ||
        header.header_size != sizeof(WfbHeaderV11))
        throw std::runtime_error("Invalid WFB1 v11 magic, version, or header size");
    if ((header.flags & ~kKnownFlags) || header.reserved0 || !IsZero(header.reserved_tail))
        throw std::runtime_error("Unknown WFB1 v11 flags or nonzero reserved fields");
    if (!header.wuge_policy_version || !header.translator_version ||
        IsZero(header.aosp_build_sha256) || IsZero(header.bionic_abi_sha256))
        throw std::runtime_error("Missing WFB1 v11 build or admission identity");

    struct Rule {
        const WfbSectionSpan& section;
        std::uint64_t base;
        std::uint64_t limit;
        std::uint32_t protection;
    };
    const Rule sections[] = {
        {header.metadata_ro, kMetadataBase, kSourceBase, PAGE_READONLY},
        {header.guest_source_ro, kSourceBase, kShadowBase, PAGE_READONLY},
        {header.wuge_shadow_rx, kShadowBase, kInitializedBase, PAGE_EXECUTE_READ},
        {header.initialized_cow, kInitializedBase, kHostTableBase, PAGE_WRITECOPY},
        {header.host_got_cow, kHostTableBase, kHostTableBase + kSlabAlignment, PAGE_WRITECOPY},
    };
    // Store the header at the beginning of the metadata view. This lets a
    // future mapper borrow it without mapping the same bytes a second time.
    if (header.metadata_ro.file_offset || header.metadata_ro.file_size < sizeof(header))
        throw std::runtime_error("WFB1 v11 metadata must contain the file header");
    std::uint64_t file_end = 0;
    for (const auto& rule : sections) {
        const auto& slab = rule.section;
        if (slab.target_va != rule.base || slab.win32_protect != rule.protection ||
            slab.reserved || !slab.file_size || slab.file_size > slab.virtual_size ||
            slab.virtual_size > rule.limit - rule.base ||
            slab.virtual_size % kSlabAlignment || slab.file_offset % kSlabAlignment ||
            slab.file_offset < file_end || slab.file_offset > file.size() ||
            slab.virtual_size > file.size() - slab.file_offset)
            throw std::runtime_error("Invalid or overlapping WFB1 v11 slab");
        // Explicit backing is required for every mapped page, including tails.
        const auto tail = file.subspan(slab.file_offset + slab.file_size,
                                      slab.virtual_size - slab.file_size);
        if (!IsZero(tail))
            throw std::runtime_error("WFB1 v11 slab tail must be zero-filled on disk");
        file_end = slab.file_offset + slab.virtual_size;
    }
    if (file_end != file.size())
        throw std::runtime_error("Unexpected data after the WFB1 v11 slabs");

    std::array<std::pair<std::uint64_t, std::uint64_t>, 7> table_ranges{};
    std::size_t table_count = 0;
    const auto metadata_table = [&](std::uint64_t address, std::uint32_t count,
                                    std::uint64_t minimum_stride) {
        const auto length = count * minimum_stride;
        if (!OptionalRange(header.metadata_ro, address, length, 8))
            return false;
        if (!count) return true;
        if (address < kMetadataBase + sizeof(header)) return false;
        table_ranges[table_count++] = {address, address + length};
        return true;
    };
    // The envelope checks the minimum extent of each table. The loader must
    // validate actual record strides, references, ordering and uniqueness.
    if (!header.image_count || header.tls_module_count > header.image_count ||
        header.phdr_count > header.image_count ||
        (header.symbol_bucket_count && !std::has_single_bit(header.symbol_bucket_count)) ||
        (header.symbol_bucket_count
            ? header.symbol_entry_count >= header.symbol_bucket_count
            : header.symbol_entry_count != 0) ||
        !metadata_table(header.image_table_va, header.image_count, 8) ||
        !metadata_table(header.phdr_table_va, header.phdr_count, 8) ||
        !metadata_table(header.symbol_hash_buckets_va, header.symbol_bucket_count, 8) ||
        !metadata_table(header.wuge_ranges_va, header.wuge_range_count, 8) ||
        !metadata_table(header.wuge_pc_map_va, header.wuge_pc_map_count, 16) ||
        !metadata_table(header.wuge_syscall_traps_va, header.wuge_syscall_trap_count, 8) ||
        !metadata_table(header.cfg_targets_va, header.cfg_target_count, 16))
        throw std::runtime_error("Invalid WFB1 v11 metadata table descriptor");
    const auto tables = std::span(table_ranges).first(table_count);
    std::ranges::sort(tables);
    for (std::size_t index = 1; index < tables.size(); ++index) {
        if (tables[index - 1].second > tables[index].first)
            throw std::runtime_error("Overlapping WFB1 v11 metadata tables");
    }

    const bool boot = (header.flags & Flag(WfbFlags::HasPreRelocatedBoot)) != 0;
    const auto& initialized = header.initialized_cow;
    if (boot != (header.boot_image_size != 0) || boot != (header.boot_oat_size != 0) ||
        !OptionalRange(initialized, header.boot_image_begin_va, header.boot_image_size, 8) ||
        !OptionalRange(initialized, header.boot_oat_begin_va, header.boot_oat_size, 8))
        throw std::runtime_error("Invalid WFB1 v11 boot image descriptors");
    const bool heap = (header.flags & Flag(WfbFlags::HasPreZygoteVmHeap)) != 0;
    const bool shadows = (header.flags & Flag(WfbFlags::HasBakedWugeShadows)) != 0;
    const auto& shadow = header.wuge_shadow_rx;
    if ((heap && (!boot || !shadows || !(header.flags & Flag(WfbFlags::HasPreInitDataBss)))) ||
        !OptionalRange(initialized, header.art_java_vm_va, heap ? 8 : 0, 8) ||
        !OptionalRange(initialized, header.art_runtime_instance_va, heap ? 8 : 0, 8) ||
        !OptionalRange(shadow, header.post_zygote_resume_pc, heap ? 1 : 0, 1) ||
        !OptionalRange(shadow, header.activity_thread_main_pc, heap ? 1 : 0, 1) ||
        (shadows != (header.wuge_range_count != 0)) ||
        (shadows != (header.wuge_pc_map_count != 0)) ||
        (!shadows && (header.cfg_target_count || header.wuge_syscall_trap_count ||
                      (header.flags & Flag(WfbFlags::AcgCompatible)))))
        throw std::runtime_error("Invalid WFB1 v11 VM or shadow descriptors");
}

} // namespace

Digest ComputeWfb11ContentDigest(std::span<const char> file) {
    constexpr auto digest_offset = offsetof(WfbHeaderV11, bundle_content_sha256);
    if (file.size() < sizeof(WfbHeaderV11))
        throw std::runtime_error("Truncated WFB1 v11 header");
    struct Hash {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE handle = nullptr;
        ~Hash() {
            if (handle) BCryptDestroyHash(handle);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } hash;
    if (BCryptOpenAlgorithmProvider(&hash.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) ||
        BCryptCreateHash(hash.algorithm, &hash.handle, nullptr, 0, nullptr, 0, 0))
        throw std::runtime_error("Cannot initialize WFB1 v11 SHA-256");
    const auto update = [&](std::span<const char> bytes) {
        while (!bytes.empty()) {
            const auto length = static_cast<ULONG>((std::min)(
                bytes.size(), static_cast<std::size_t>((std::numeric_limits<ULONG>::max)())));
            if (BCryptHashData(hash.handle, reinterpret_cast<PUCHAR>(
                    const_cast<char*>(bytes.data())), length, 0))
                throw std::runtime_error("Cannot hash WFB1 v11 file contents");
            bytes = bytes.subspan(length);
        }
    };
    constexpr std::array<char, sizeof(Digest)> zero{};
    update(file.first(digest_offset));
    update(zero);
    update(file.subspan(digest_offset + zero.size()));
    Digest digest{};
    if (BCryptFinishHash(hash.handle, digest.data(), static_cast<ULONG>(digest.size()), 0))
        throw std::runtime_error("Cannot finish WFB1 v11 SHA-256");
    return digest;
}

bool ValidateWfb11Envelope(std::span<const char> file, WfbHeaderV11& header,
                          std::wstring& error) {
    static_assert(std::endian::native == std::endian::little);
    header = {};
    error.clear();
    try {
        if (file.size() < sizeof(WfbHeaderV11))
            throw std::runtime_error("Truncated WFB1 v11 header");
        WfbHeaderV11 candidate{};
        std::memcpy(&candidate, file.data(), sizeof(candidate));
        ValidateEnvelope(file, candidate);
        if (ComputeWfb11ContentDigest(file) != candidate.bundle_content_sha256)
            throw std::runtime_error("WFB1 v11 file digest mismatch");
        header = candidate;
        return true;
    } catch (const std::runtime_error& failure) {
        const std::string_view message(failure.what());
        error.assign(message.begin(), message.end());
        return false;
    }
}

} // namespace winand::wfb
