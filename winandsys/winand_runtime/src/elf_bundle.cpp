#include "elf_bundle.h"

#include "encoding.h"
#include "wfb11.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace winand::elf {

namespace {

constexpr char kMagic[4] = {'W', 'F', 'B', '1'};
// v3 appends shadow-PC thunk sites; v4 removes Windows TLS-vector fixups;
// v5 binds generated guest-state thunks through the documented TLS API;
// v6 carries private local ELF code ranges for lazy WUGE dispatch; v7 binds
// snapshots to source-validated admission; v8 preserves pristine TLS code for
// translation into generation-owned executable shadows; v9 stores complete,
// canonical-address-layout payloads for direct copy-on-write file mapping;
// v10 stores precompiled CIE/FDE programs so restore never reparses .eh_frame.
constexpr std::uint32_t kFormatVersion = 10;
constexpr std::uint32_t kMinReadableVersion = 10;
constexpr std::uint32_t kHeaderSize = 128;
constexpr std::uint64_t kAlignment = 64 * 1024;
constexpr ULONG kMemReservePlaceholder = 0x00040000;
constexpr ULONG kMemReplacePlaceholder = 0x00004000;
constexpr ULONG kMemPreservePlaceholder = 0x00000002;
constexpr ULONG kMemRelease = 0x00008000;

using VirtualAlloc2Fn = PVOID (WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, void*, ULONG);
using MapViewOfFile3Fn = PVOID (WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T,
                                         ULONG, ULONG, void*, ULONG);
using UnmapViewOfFile2Fn = BOOL (WINAPI*)(HANDLE, PVOID, ULONG);

HMODULE KernelBase() noexcept {
    auto module = GetModuleHandleW(L"kernelbase.dll");
    return module ? module : GetModuleHandleW(L"kernel32.dll");
}

VirtualAlloc2Fn GetVirtualAlloc2() noexcept {
    return reinterpret_cast<VirtualAlloc2Fn>(GetProcAddress(KernelBase(), "VirtualAlloc2"));
}

MapViewOfFile3Fn GetMapViewOfFile3() noexcept {
    return reinterpret_cast<MapViewOfFile3Fn>(GetProcAddress(KernelBase(), "MapViewOfFile3"));
}

UnmapViewOfFile2Fn GetUnmapViewOfFile2() noexcept {
    return reinterpret_cast<UnmapViewOfFile2Fn>(GetProcAddress(KernelBase(), "UnmapViewOfFile2"));
}

struct Writer {
    std::vector<unsigned char> bytes;
    void U16(std::uint16_t v) { Append(&v, sizeof(v)); }
    void U32(std::uint32_t v) { Append(&v, sizeof(v)); }
    void U64(std::uint64_t v) { Append(&v, sizeof(v)); }
    void I64(std::int64_t v) { Append(&v, sizeof(v)); }
    void Raw(const void* p, size_t n) { Append(p, n); }
    void Str(const std::string& s) {
        U16(static_cast<std::uint16_t>(s.size()));
        Append(s.data(), s.size());
    }
    size_t Size() const { return bytes.size(); }
    void Align(std::uint64_t alignment) {
        while (bytes.size() % alignment) bytes.push_back(0);
    }
    void PatchU64(size_t offset, std::uint64_t v) {
        std::memcpy(bytes.data() + offset, &v, sizeof(v));
    }
    void PatchBytes(size_t offset, const unsigned char* p, size_t n) {
        std::memcpy(bytes.data() + offset, p, n);
    }

private:
    void Append(const void* p, size_t n) {
        const auto* b = static_cast<const unsigned char*>(p);
        bytes.insert(bytes.end(), b, b + n);
    }
};

struct Reader {
    const unsigned char* base;
    size_t size;
    size_t pos = 0;
    void Need(size_t n) const {
        if (n > size - pos) throw std::runtime_error("Truncated framework bundle");
    }
    std::uint16_t U16() { Need(2); std::uint16_t v; std::memcpy(&v, base + pos, 2); pos += 2; return v; }
    std::uint32_t U32() { Need(4); std::uint32_t v; std::memcpy(&v, base + pos, 4); pos += 4; return v; }
    std::uint64_t U64() { Need(8); std::uint64_t v; std::memcpy(&v, base + pos, 8); pos += 8; return v; }
    std::int64_t I64() { return static_cast<std::int64_t>(U64()); }
    std::string Str() {
        const auto len = U16();
        Need(len);
        std::string s(reinterpret_cast<const char*>(base + pos), len);
        pos += len;
        return s;
    }
    void Skip(size_t n) { Need(n); pos += n; }
    void Align(std::uint64_t alignment) {
        const size_t rem = pos % alignment;
        if (rem) Skip(alignment - rem);
    }
};

} // namespace

std::array<unsigned char, 32> BundleSha256(std::span<const char> bytes) {
    std::array<unsigned char, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        throw std::runtime_error("Cannot open SHA-256 provider");
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (status == 0 && !bytes.empty())
        status = BCryptHashData(hash, reinterpret_cast<PUCHAR>(
            const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()), 0);
    if (status == 0)
        status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) throw std::runtime_error("SHA-256 computation failed");
    return digest;
}

bool GuestExecutionAdmission::MatchesExecutable(std::span<const char> bytes) const noexcept {
    try {
        return IsValid() && BundleSha256(bytes) == executable_sha256_;
    } catch (...) {
        return false;
    }
}

void UnmapBundleImageView(void* view) noexcept {
    if (!view) return;
    const auto unmap = GetUnmapViewOfFile2();
    if (unmap) unmap(GetCurrentProcess(), view, kMemPreservePlaceholder);
    else UnmapViewOfFile(view);
}

void* ReserveBundleArena(std::uint64_t base, std::uint64_t size,
                         std::wstring& error) noexcept {
    if (!base || !size || base % kAlignment || size % kAlignment) {
        error = L"Prepared bundle arena is not allocation-granularity aligned.";
        return nullptr;
    }
    const auto allocate = GetVirtualAlloc2();
    if (!allocate || !GetMapViewOfFile3() || !GetUnmapViewOfFile2()) {
        error = L"Windows placeholder mapping APIs are unavailable.";
        return nullptr;
    }
    void* result = allocate(GetCurrentProcess(),
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(base)),
        static_cast<SIZE_T>(size), MEM_RESERVE | kMemReservePlaceholder,
        PAGE_NOACCESS, nullptr, 0);
    if (result != reinterpret_cast<void*>(static_cast<std::uintptr_t>(base))) {
        error = L"Cannot reserve the prepared bundle placeholder arena (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        return nullptr;
    }
    return result;
}

bool WriteFrameworkBundle(const BundleData& bundle,
                          const std::filesystem::path& output_path,
                          std::wstring& error) {
    try {
        const auto align_up = [](std::uint64_t value) {
            return (value + kAlignment - 1) / kAlignment * kAlignment;
        };
        // Build complete address-layout payloads at AOT time. The runtime can
        // map these at the canonical guest base without allocating an image,
        // copying PT_LOAD segments, or rebuilding BSS/gap pages.
        std::vector<std::vector<char>> image_payloads;
        std::vector<std::array<unsigned char, 32>> payload_hashes;
        image_payloads.reserve(bundle.images.size());
        payload_hashes.reserve(bundle.images.size());
        for (const auto& image : bundle.images) {
            if (!image.capture.allocation_size ||
                image.capture.allocation_size > SIZE_MAX)
                throw std::runtime_error("Invalid prepared image allocation size");
            if (image.capture.allocation_size > UINT64_MAX - (kAlignment - 1))
                throw std::runtime_error("Prepared image allocation size overflows mapping alignment");
            const auto mapped_size = align_up(image.capture.allocation_size);
            if (mapped_size > SIZE_MAX)
                throw std::runtime_error("Prepared image mapping exceeds the process address space");
            std::vector<char> payload(static_cast<size_t>(mapped_size), 0);
            size_t source_cursor = 0;
            for (const auto& segment : image.capture.segments) {
                if (source_cursor > image.capture.segment_bytes.size() ||
                    segment.address > payload.size() ||
                    segment.memory_size > payload.size() - segment.address ||
                    segment.memory_size > image.capture.segment_bytes.size() - source_cursor ||
                    segment.file_size > segment.memory_size)
                    throw std::runtime_error("Prepared image segment exceeds its address-layout payload");
                std::memcpy(payload.data() + segment.address,
                    image.capture.segment_bytes.data() + source_cursor,
                    static_cast<size_t>(segment.memory_size));
                source_cursor += static_cast<size_t>(segment.memory_size);
            }
            if (source_cursor != image.capture.segment_bytes.size())
                throw std::runtime_error("Prepared image segment payload has trailing bytes");
            payload_hashes.push_back(BundleSha256(payload));
            image_payloads.push_back(std::move(payload));
        }
        const auto build_layout_manifest = [&](const std::vector<std::uint64_t>& offsets) {
            // Reuse the established manifest encoder, substituting the full
            // image digest and full allocation size in each image record.
            Writer manifest;
            for (size_t index = 0; index < bundle.images.size(); ++index) {
                const auto& image = bundle.images[index];
                if (!image.capture.admission.IsValid() ||
                    !image.capture.admission.MatchesSourceDigest(image.original_sha256))
                    throw std::runtime_error("Framework bundle image lacks source-bound WUGE admission");
                manifest.Str(image.name); manifest.Str(image.guest_path);
                manifest.Raw(image.original_sha256.data(), 32);
                manifest.Raw(payload_hashes[index].data(), 32);
                manifest.U64(image.canonical_offset);
                manifest.U64(image.capture.capture_base);
                manifest.U64(image.capture.allocation_size);
                manifest.U32(static_cast<std::uint32_t>(image.capture.tls_module_id));
                manifest.U32(image.uses_bionic ? 1 : 0);
                manifest.U64(image.capture.tls_size);
                manifest.U64(image.capture.tls_initialized_size);
                manifest.U64(image.capture.tls_alignment);
                manifest.U64(image.capture.tls_segment_address);
                manifest.I64(image.capture.entry_point_offset == UINT64_MAX ? -1 : static_cast<std::int64_t>(image.capture.entry_point_offset));
                manifest.I64(image.capture.program_headers_offset == UINT64_MAX ? -1 : static_cast<std::int64_t>(image.capture.program_headers_offset));
                manifest.U16(image.capture.program_header_entry_size); manifest.U16(image.capture.program_header_count);
                manifest.U32(static_cast<std::uint32_t>(image.dependencies.size()));
                for (const auto& dep : image.dependencies) manifest.Str(dep);
                manifest.U32(static_cast<std::uint32_t>(image.capture.segments.size()));
                for (const auto& segment : image.capture.segments) {
                    manifest.U64(segment.address); manifest.U64(segment.memory_size);
                    manifest.U64(segment.file_size); manifest.U64(segment.file_offset);
                    manifest.U32(segment.protection); manifest.U32(0);
                }
                if (image.capture.unwind_programs.size() > 65536)
                    throw std::runtime_error("Too many precompiled unwind programs");
                manifest.U32(static_cast<std::uint32_t>(image.capture.unwind_programs.size()));
                std::uint64_t unwind_bytes = 0;
                for (const auto& program : image.capture.unwind_programs) {
                    if (!program.code_alignment ||
                        program.function_begin >= program.function_end ||
                        program.function_end > image.capture.allocation_size ||
                        program.cie_instructions.size() > 1024 * 1024 ||
                        program.fde_instructions.size() > 1024 * 1024 ||
                        unwind_bytes > 64 * 1024 * 1024 -
                            program.cie_instructions.size() ||
                        unwind_bytes + program.cie_instructions.size() >
                            64 * 1024 * 1024 - program.fde_instructions.size())
                        throw std::runtime_error("Invalid precompiled unwind program");
                    unwind_bytes += program.cie_instructions.size() +
                        program.fde_instructions.size();
                    manifest.U64(program.function_begin);
                    manifest.U64(program.function_end);
                    manifest.U64(program.code_alignment);
                    manifest.I64(program.data_alignment);
                    manifest.U64(program.return_register);
                    const std::uint32_t flags =
                        (program.has_personality_augmentation ? 1u : 0u) |
                        (program.has_lsda_encoding ? 2u : 0u) |
                        (program.has_fde_augmentation ? 4u : 0u) |
                        (program.has_signal_frame ? 8u : 0u) |
                        (program.has_legacy_eh_augmentation ? 16u : 0u);
                    manifest.U32(flags);
                    manifest.U32(static_cast<std::uint32_t>(program.cie_instructions.size()));
                    if (!program.cie_instructions.empty())
                        manifest.Raw(program.cie_instructions.data(), program.cie_instructions.size());
                    manifest.U32(static_cast<std::uint32_t>(program.fde_instructions.size()));
                    if (!program.fde_instructions.empty())
                        manifest.Raw(program.fde_instructions.data(), program.fde_instructions.size());
                }
                const bool canonical = image.canonical_offset <= UINT64_MAX - bundle.canonical_base &&
                    image.capture.capture_base == bundle.canonical_base + image.canonical_offset;
                const auto needs_binding = [canonical](const SnapshotFixup& fixup) {
                    return !canonical || fixup.kind != SnapshotFixupKind::kGuestPointer;
                };
                const auto binding_count = std::ranges::count_if(image.capture.fixups, needs_binding);
                if (binding_count > UINT32_MAX)
                    throw std::runtime_error("Too many bundle fixups");
                manifest.U32(static_cast<std::uint32_t>(binding_count));
                for (const auto& fixup : image.capture.fixups) {
                    if (fixup.offset > image.capture.allocation_size ||
                        sizeof(std::uint64_t) > image.capture.allocation_size - fixup.offset)
                        throw std::runtime_error("Prepared image contains an invalid fixup range");
                    if (!needs_binding(fixup)) continue;
                    manifest.U64(fixup.offset); manifest.U32(static_cast<std::uint32_t>(fixup.kind));
                    manifest.U32(fixup.aux); manifest.U64(fixup.extra);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.trap_sites.size()));
                for (const auto site : image.capture.trap_sites) manifest.U64(site);
                manifest.U32(static_cast<std::uint32_t>(image.capture.initializers.size()));
                for (const auto init : image.capture.initializers) manifest.U64(init);
                manifest.U32(static_cast<std::uint32_t>(image.capture.functions.size()));
                for (const auto& sym : image.capture.functions) { manifest.Str(sym.name); manifest.U64(sym.offset); manifest.U64(sym.size); }
                manifest.U32(static_cast<std::uint32_t>(image.capture.guest_code_ranges.size()));
                for (const auto& range : image.capture.guest_code_ranges) {
                    if (!range.size || range.offset > image.capture.allocation_size || range.size > image.capture.allocation_size - range.offset)
                        throw std::runtime_error("Invalid captured WUGE guest code range");
                    manifest.U64(range.offset); manifest.U64(range.size);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.objects.size()));
                for (const auto& sym : image.capture.objects) { manifest.Str(sym.name); manifest.U64(sym.offset); manifest.U64(sym.size); }
                manifest.U32(static_cast<std::uint32_t>(image.capture.tls_symbols.size()));
                for (const auto& sym : image.capture.tls_symbols) { manifest.Str(sym.first); manifest.U64(sym.second); }
                manifest.U32(static_cast<std::uint32_t>(image.capture.import_names.size()));
                for (const auto& name : image.capture.import_names) manifest.Str(name);
                manifest.U32(static_cast<std::uint32_t>(image.capture.thunk_sites.size()));
                for (const auto& thunk : image.capture.thunk_sites) { manifest.U64(thunk.site_offset); manifest.U64(thunk.thunk_offset); manifest.U64(thunk.thunk_size); }
                manifest.U32(image.capture.admission.PolicyVersion()); manifest.U32(image.capture.admission.TlsFormatVersion());
                manifest.U32(image.capture.admission.SyscallPlanVersion()); manifest.U32(image.capture.admission.CoverageFlags());
                manifest.Raw(image.capture.admission.SourceSha256().data(), 32);
                manifest.Raw(image.capture.admission.ExecutableSha256().data(), 32);
                manifest.Raw(image.capture.admission.TlsPayloadSha256().data(), 32);
                manifest.Raw(image.capture.admission.TlsPlanSha256().data(), 32);
                manifest.Raw(image.capture.admission.SyscallPlanSha256().data(), 32);
                manifest.U64(offsets[index]); manifest.U64(image_payloads[index].size());
            }
            return manifest;
        };
        const std::vector<std::uint64_t> placeholders(bundle.images.size(), 0);
        const auto sizing_manifest = build_layout_manifest(placeholders);
        std::vector<std::uint64_t> payload_offsets(bundle.images.size(), 0);
        std::uint64_t cursor = align_up(kHeaderSize + sizing_manifest.Size());
        for (size_t i = 0; i < bundle.images.size(); ++i) {
            payload_offsets[i] = cursor;
            cursor = align_up(cursor + image_payloads[i].size());
        }
        const auto manifest = build_layout_manifest(payload_offsets);

        Writer w;
        w.Raw(kMagic, 4);
        w.U32(kFormatVersion);
        w.U32(kHeaderSize);
        w.U32(static_cast<std::uint32_t>(bundle.images.size()));
        w.U32(0); // reserved
        w.U64(bundle.canonical_base);
        w.U64(bundle.arena_size);
        w.U64(kHeaderSize);
        w.U64(manifest.Size());
        const auto digest = BundleSha256(std::span<const char>(
            reinterpret_cast<const char*>(manifest.bytes.data()), manifest.Size()));
        w.Raw(digest.data(), digest.size());
        while (w.Size() < kHeaderSize) w.bytes.push_back(0);

        std::error_code ec;
        std::filesystem::create_directories(output_path.parent_path(), ec);
        const auto temp_path = std::filesystem::path(output_path.wstring() + L".tmp");
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, temp_path.c_str(), L"wb") != 0 || !file) {
            error = L"Cannot create framework bundle temp file.";
            return false;
        }
        bool written = std::fwrite(w.bytes.data(), 1, w.bytes.size(), file) == w.bytes.size() &&
            std::fwrite(manifest.bytes.data(), 1, manifest.Size(), file) == manifest.Size();
        std::uint64_t file_cursor = kHeaderSize + manifest.Size();
        std::array<unsigned char, 64 * 1024> zero_padding{};
        const auto write_padding = [&](std::uint64_t count) {
            while (count) {
                const auto chunk = static_cast<size_t>((std::min)(
                    count, static_cast<std::uint64_t>(zero_padding.size())));
                if (std::fwrite(zero_padding.data(), 1, chunk, file) != chunk)
                    return false;
                count -= chunk;
            }
            return true;
        };
        for (size_t i = 0; written && i < image_payloads.size(); ++i) {
            if (file_cursor > payload_offsets[i]) {
                written = false;
                break;
            }
            written = write_padding(payload_offsets[i] - file_cursor);
            if (!written) break;
            const auto& payload = image_payloads[i];
            written = std::fwrite(payload.data(), 1, payload.size(), file) == payload.size();
            file_cursor = payload_offsets[i] + payload.size();
        }
        const bool closed = std::fclose(file) == 0;
        if (!written || !closed) {
            error = L"Cannot write framework bundle.";
            std::filesystem::remove(temp_path, ec);
            return false;
        }
        std::filesystem::rename(temp_path, output_path, ec);
        if (ec) {
            error = L"Cannot publish framework bundle.";
            std::filesystem::remove(temp_path, ec);
            return false;
        }
        return true;
    } catch (const std::exception& failure) {
        error = winand::decode_text(failure.what());
        return false;
    }
}

bool FrameworkBundle::Materialize(BundleImage& image, std::wstring& error) {
    if (image.materialized) return true;
    if (!view_ || image.payload_offset > view_size_ ||
        image.payload_size > view_size_ - image.payload_offset) {
        error = L"Framework bundle payload is unavailable.";
        return false;
    }
    const auto* payload = reinterpret_cast<const char*>(view_ + image.payload_offset);
    if (image.payload_size < image.capture.allocation_size ||
        image.payload_size % kAlignment != 0) {
        error = L"Prepared image payload does not cover an aligned image allocation.";
        return false;
    }
    if (BundleSha256(std::span<const char>(payload, static_cast<size_t>(image.payload_size))) != image.snapshot_sha256) {
        error = L"Framework bundle snapshot hash mismatch.";
        return false;
    }
    image.capture.segment_bytes.clear();
    image.capture.segment_bytes.reserve(static_cast<size_t>(image.payload_size));
    for (const auto& segment : image.capture.segments) {
        if (segment.address > image.payload_size ||
            segment.memory_size > image.payload_size - segment.address) {
            error = L"Prepared image segment exceeds its mapped payload.";
            image.capture.segment_bytes.clear();
            return false;
        }
        image.capture.segment_bytes.insert(image.capture.segment_bytes.end(),
            payload + segment.address, payload + segment.address + segment.memory_size);
    }
    image.materialized = true;
    return true;
}

void* FrameworkBundle::MapImage(const BundleImage& image, void* desired_base,
                                std::wstring& error) const noexcept {
    const auto view_size = image.payload_size;
    if (image.payload_offset > UINT64_MAX - view_file_offset_) {
        error = L"Prepared image file offset overflows.";
        return nullptr;
    }
    const auto file_offset = view_file_offset_ + image.payload_offset;
    if (image.canonical_offset > UINT64_MAX - data_.canonical_base) {
        error = L"Prepared image canonical address overflows.";
        return nullptr;
    }
    const auto canonical_base = data_.canonical_base + image.canonical_offset;
    if (!copy_mapping_ || !view_ || file_offset < view_file_offset_ ||
        reinterpret_cast<std::uintptr_t>(desired_base) != canonical_base ||
        file_offset % kAlignment != 0 || view_size < image.capture.allocation_size ||
        view_size % kAlignment != 0 || image.payload_offset > view_size_ ||
        view_size > view_size_ - image.payload_offset ||
        image.canonical_offset > data_.arena_size ||
        view_size > data_.arena_size - image.canonical_offset ||
        !desired_base || reinterpret_cast<std::uintptr_t>(desired_base) % kAlignment != 0) {
        error = L"Prepared image mapping metadata is invalid.";
        return nullptr;
    }
    const auto map_view = GetMapViewOfFile3();
    if (!map_view) {
        error = L"Windows MapViewOfFile3 placeholder mapping support is unavailable.";
        return nullptr;
    }
    // Split the arena placeholder so this image owns an exact replaceable
    // range. The surrounding reservation remains available for WUGE shadows.
    if (!VirtualFree(desired_base, static_cast<SIZE_T>(view_size),
            kMemRelease | kMemPreservePlaceholder)) {
        error = L"Cannot split the prepared bundle placeholder (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        return nullptr;
    }
    void* mapped = map_view(copy_mapping_, GetCurrentProcess(), desired_base,
        file_offset, static_cast<SIZE_T>(view_size),
        kMemReplacePlaceholder, PAGE_EXECUTE_WRITECOPY, nullptr, 0);
    if (mapped != desired_base) {
        if (mapped) UnmapBundleImageView(mapped);
        error = L"Cannot map prepared image into its placeholder (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        return nullptr;
    }
    return mapped;
}

FrameworkBundle::~FrameworkBundle() { Close(); }

void FrameworkBundle::Close() noexcept {
    if (map_base_) UnmapViewOfFile(map_base_);
    if (copy_mapping_) CloseHandle(copy_mapping_);
    if (mapping_) CloseHandle(mapping_);
    if (file_) CloseHandle(file_);
    map_base_ = nullptr;
    view_ = nullptr;
    mapping_ = nullptr;
    copy_mapping_ = nullptr;
    file_ = nullptr;
    view_size_ = 0;
    view_file_offset_ = 0;
    data_ = {};
}

const BundleImage* FrameworkBundle::Find(std::string_view name) const noexcept {
    for (const auto& image : data_.images)
        if (image.name == name) return &image;
    return nullptr;
}

BundleImage* FrameworkBundle::Find(std::string_view name) noexcept {
    for (auto& image : data_.images)
        if (image.name == name) return &image;
    return nullptr;
}

bool FrameworkBundle::Open(const std::filesystem::path& path, std::wstring& error) {
    return OpenRange(path, 0, 0, error);
}

bool FrameworkBundle::OpenRange(const std::filesystem::path& path,
                                std::uint64_t offset, std::uint64_t size,
                                std::wstring& error) {
    Close();
    // The copy-on-write section is executable, so Windows requires both
    // GENERIC_READ and GENERIC_EXECUTE on the backing file handle.
    file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_EXECUTE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!file_ || file_ == INVALID_HANDLE_VALUE) {
        file_ = nullptr;
        error = L"Cannot open framework bundle (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        return false;
    }
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(file_, &file_size) || file_size.QuadPart < 0) {
        error = L"Cannot size framework bundle.";
        Close();
        return false;
    }
    const std::uint64_t total = static_cast<std::uint64_t>(file_size.QuadPart);
    if (!size) {
        if (offset) {
            error = L"Invalid framework bundle range.";
            Close();
            return false;
        }
        size = total;
    }
    if (offset > total || size > total - offset) {
        error = L"Framework bundle range is outside the file.";
        Close();
        return false;
    }
    // MapViewOfFile offsets must be allocation-granularity aligned (64 KiB);
    // overlay sections start at arbitrary offsets, so map from the aligned
    // floor and adjust the view pointer (unmapping uses the raw base).
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const std::uint64_t granularity = system_info.dwAllocationGranularity
        ? system_info.dwAllocationGranularity : 0x10000;
    const std::uint64_t aligned = offset & ~(granularity - 1);
    const std::uint64_t delta = offset - aligned;
    view_size_ = static_cast<size_t>(size);
    mapping_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping_) {
        error = L"Cannot create framework bundle mappings (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        Close();
        return false;
    }
    const DWORD offset_low = static_cast<DWORD>(aligned & 0xffffffffULL);
    const DWORD offset_high = static_cast<DWORD>(aligned >> 32);
    map_base_ = static_cast<const unsigned char*>(
        MapViewOfFile(mapping_, FILE_MAP_READ, offset_high, offset_low,
                      view_size_ + static_cast<size_t>(delta)));
    if (!map_base_) {
        error = L"Cannot view framework bundle (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        Close();
        return false;
    }
    view_ = map_base_ + delta;
    view_file_offset_ = offset;
    if (!ParseView(error)) return false;

    copy_mapping_ = CreateFileMappingW(file_, nullptr, PAGE_EXECUTE_WRITECOPY, 0, 0, nullptr);
    if (!copy_mapping_) {
        error = L"Cannot create framework bundle copy-on-write mapping (Windows error " +
            std::to_wstring(GetLastError()) + L").";
        Close();
        return false;
    }
    return true;
}

bool FrameworkBundle::ParseView(std::wstring& error) {
    try {
        // v11 uses a 16-bit version followed by a 16-bit header size.
        // Detect it before interpreting any fields using the v10 layout.
        if (view_size_ >= 6 && std::memcmp(view_, kMagic, sizeof(kMagic)) == 0) {
            std::uint16_t version = 0;
            std::memcpy(&version, view_ + sizeof(kMagic), sizeof(version));
            if (version == wfb::kVersion) {
                wfb::WfbHeaderV11 header{};
                if (wfb::ValidateWfb11Envelope(
                        {reinterpret_cast<const char*>(view_), view_size_}, header, error)) {
                    error = L"WFB1 v11 envelope is valid, but this runtime has no "
                        L"WFB1 v11 ELF, WUGE, or ART restore implementation.";
                }
                Close();
                return false;
            }
        }
        Reader r{view_, view_size_};
        if (r.size < kHeaderSize || std::memcmp(r.base, kMagic, 4) != 0)
            throw std::runtime_error("Bad framework bundle magic");
        r.pos = 4;
        const auto version = r.U32();
        const auto header_size = r.U32();
        const auto image_count = r.U32();
        r.U32();
        const auto canonical_base = r.U64();
        const auto arena_size = r.U64();
        const auto manifest_offset = r.U64();
        const auto manifest_size = r.U64();
        unsigned char stored_hash[32]{};
        r.Need(32);
        std::memcpy(stored_hash, r.base + r.pos, 32);
        if (version < kMinReadableVersion || version > kFormatVersion ||
            header_size != kHeaderSize ||
            manifest_offset != kHeaderSize ||
            manifest_offset > view_size_ || manifest_size > view_size_ - manifest_offset)
            throw std::runtime_error("Invalid framework bundle header");
        const auto digest = BundleSha256(std::span<const char>(
            reinterpret_cast<const char*>(view_ + manifest_offset),
            static_cast<size_t>(manifest_size)));
        if (std::memcmp(digest.data(), stored_hash, 32) != 0)
            throw std::runtime_error("Framework bundle manifest hash mismatch");

        if (!canonical_base || !arena_size ||
            canonical_base % kAlignment || arena_size % kAlignment ||
            canonical_base > UINT64_MAX - arena_size)
            throw std::runtime_error("Invalid framework bundle canonical arena");

        BundleData parsed;
        parsed.canonical_base = canonical_base;
        parsed.arena_size = arena_size;
        Reader m{view_ + manifest_offset, static_cast<size_t>(manifest_size)};
        std::vector<std::pair<std::uint64_t, std::uint64_t>> payload_ranges;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> guest_ranges;
        std::vector<std::string> image_names;
        payload_ranges.reserve(image_count);
        guest_ranges.reserve(image_count);
        image_names.reserve(image_count);
        for (std::uint32_t i = 0; i < image_count; ++i) {
            BundleImage image;
            image.name = m.Str();
            image.guest_path = m.Str();
            m.Need(32);
            std::memcpy(image.original_sha256.data(), m.base + m.pos, 32); m.pos += 32;
            m.Need(32);
            std::memcpy(image.snapshot_sha256.data(), m.base + m.pos, 32); m.pos += 32;
            image.canonical_offset = m.U64();
            image.capture.capture_base = m.U64();
            image.capture.allocation_size = m.U64();
            const auto tls_id = m.U32();
            image.uses_bionic = m.U32() != 0;
            image.capture.tls_size = m.U64();
            image.capture.tls_initialized_size = m.U64();
            image.capture.tls_alignment = m.U64();
            image.capture.tls_segment_address = m.U64();
            image.capture.tls_module_id = tls_id;
            const auto entry = m.I64();
            const auto phdrs = m.I64();
            image.capture.entry_point_offset =
                entry < 0 ? UINT64_MAX : static_cast<std::uint64_t>(entry);
            image.capture.program_headers_offset =
                phdrs < 0 ? UINT64_MAX : static_cast<std::uint64_t>(phdrs);
            image.capture.program_header_entry_size = m.U16();
            image.capture.program_header_count = m.U16();
            const auto dep_count = m.U32();
            for (std::uint32_t d = 0; d < dep_count; ++d)
                image.dependencies.push_back(m.Str());
            const auto segment_count = m.U32();
            for (std::uint32_t s = 0; s < segment_count; ++s) {
                Image::SnapshotSegment segment;
                segment.address = m.U64();
                segment.memory_size = m.U64();
                segment.file_size = m.U64();
                segment.file_offset = m.U64();
                segment.protection = m.U32();
                m.U32();
                image.capture.segments.push_back(segment);
            }
            const auto unwind_count = m.U32();
            if (unwind_count > 65536 || unwind_count > m.size / 44)
                throw std::runtime_error("Invalid precompiled unwind program count");
            std::uint64_t total_unwind_bytes = 0;
            image.capture.unwind_programs.reserve(unwind_count);
            for (std::uint32_t unwind_index = 0; unwind_index < unwind_count; ++unwind_index) {
                detail::EhFrameCfiProgram program;
                program.function_begin = m.U64();
                program.function_end = m.U64();
                program.code_alignment = m.U64();
                program.data_alignment = m.I64();
                program.return_register = m.U64();
                const auto flags = m.U32();
                if ((flags & ~31u) || !program.code_alignment ||
                    program.function_begin >= program.function_end ||
                    program.function_end > image.capture.allocation_size)
                    throw std::runtime_error("Invalid precompiled unwind program metadata");
                program.has_personality_augmentation = (flags & 1u) != 0;
                program.has_lsda_encoding = (flags & 2u) != 0;
                program.has_fde_augmentation = (flags & 4u) != 0;
                program.has_signal_frame = (flags & 8u) != 0;
                program.has_legacy_eh_augmentation = (flags & 16u) != 0;
                const auto cie_size = m.U32();
                if (cie_size > 1024 * 1024 ||
                    total_unwind_bytes > 64 * 1024 * 1024 - cie_size)
                    throw std::runtime_error("Invalid precompiled CIE instruction size");
                m.Need(cie_size);
                program.cie_instructions.assign(
                    reinterpret_cast<const char*>(m.base + m.pos),
                    reinterpret_cast<const char*>(m.base + m.pos + cie_size));
                m.pos += cie_size;
                total_unwind_bytes += cie_size;
                const auto fde_size = m.U32();
                if (fde_size > 1024 * 1024 ||
                    total_unwind_bytes > 64 * 1024 * 1024 - fde_size)
                    throw std::runtime_error("Invalid precompiled FDE instruction size");
                m.Need(fde_size);
                program.fde_instructions.assign(
                    reinterpret_cast<const char*>(m.base + m.pos),
                    reinterpret_cast<const char*>(m.base + m.pos + fde_size));
                m.pos += fde_size;
                total_unwind_bytes += fde_size;
                image.capture.unwind_programs.push_back(std::move(program));
            }
            const auto fixup_count = m.U32();
            for (std::uint32_t f = 0; f < fixup_count; ++f) {
                SnapshotFixup fixup;
                fixup.offset = m.U64();
                fixup.kind = static_cast<SnapshotFixupKind>(m.U32());
                switch (fixup.kind) {
                case SnapshotFixupKind::kHostFunction:
                case SnapshotFixupKind::kTlsLookup:
                case SnapshotFixupKind::kDispatcher:
                case SnapshotFixupKind::kGuestPointer:
                case SnapshotFixupKind::kTlsModule:
                    break;
                default:
                    throw std::runtime_error("Unsupported framework bundle fixup kind");
                }
                fixup.aux = m.U32();
                fixup.extra = m.U64();
                image.capture.fixups.push_back(fixup);
            }
            const auto trap_count = m.U32();
            for (std::uint32_t t = 0; t < trap_count; ++t)
                image.capture.trap_sites.push_back(m.U64());
            const auto init_count = m.U32();
            for (std::uint32_t t = 0; t < init_count; ++t)
                image.capture.initializers.push_back(m.U64());
            const auto function_count = m.U32();
            for (std::uint32_t s2 = 0; s2 < function_count; ++s2) {
                SnapshotCapture::SymbolInfo sym;
                sym.name = m.Str();
                sym.offset = m.U64();
                sym.size = m.U64();
                image.capture.functions.push_back(std::move(sym));
            }
            const auto guest_code_range_count = m.U32();
            if (guest_code_range_count > m.size / 16)
                throw std::runtime_error("Invalid WUGE guest code range count");
            for (std::uint32_t range_index = 0;
                 range_index < guest_code_range_count; ++range_index) {
                SnapshotCapture::GuestCodeRange range;
                range.offset = m.U64();
                range.size = m.U64();
                if (!range.size || range.offset > image.capture.allocation_size ||
                    range.size > image.capture.allocation_size - range.offset)
                    throw std::runtime_error("Invalid WUGE guest code range");
                image.capture.guest_code_ranges.push_back(range);
            }
            const auto object_count = m.U32();
            for (std::uint32_t s2 = 0; s2 < object_count; ++s2) {
                SnapshotCapture::SymbolInfo sym;
                sym.name = m.Str();
                sym.offset = m.U64();
                sym.size = m.U64();
                image.capture.objects.push_back(std::move(sym));
            }
            const auto tls_symbol_count = m.U32();
            for (std::uint32_t s2 = 0; s2 < tls_symbol_count; ++s2) {
                std::string name = m.Str();
                const auto offset = m.U64();
                image.capture.tls_symbols.emplace_back(std::move(name), offset);
            }
            const auto import_count = m.U32();
            for (std::uint32_t s2 = 0; s2 < import_count; ++s2)
                image.capture.import_names.push_back(m.Str());
            const auto thunk_count = m.U32();
            for (std::uint32_t s2 = 0; s2 < thunk_count; ++s2) {
                SnapshotCapture::ThunkSite thunk;
                thunk.site_offset = m.U64();
                thunk.thunk_offset = m.U64();
                thunk.thunk_size = m.U64();
                image.capture.thunk_sites.push_back(thunk);
            }
            image.capture.admission.policy_version_ = m.U32();
            image.capture.admission.tls_format_version_ = m.U32();
            image.capture.admission.syscall_plan_version_ = m.U32();
            image.capture.admission.coverage_flags_ = m.U32();
            m.Need(32);
            std::memcpy(image.capture.admission.source_sha256_.data(), m.base + m.pos, 32);
            m.pos += 32;
            m.Need(32);
            std::memcpy(image.capture.admission.executable_sha256_.data(), m.base + m.pos, 32);
            m.pos += 32;
            m.Need(32);
            std::memcpy(image.capture.admission.tls_payload_sha256_.data(), m.base + m.pos, 32);
            m.pos += 32;
            m.Need(32);
            std::memcpy(image.capture.admission.tls_plan_sha256_.data(), m.base + m.pos, 32);
            m.pos += 32;
            m.Need(32);
            std::memcpy(image.capture.admission.syscall_plan_sha256_.data(), m.base + m.pos, 32);
            m.pos += 32;
            if (!image.capture.admission.IsValid() ||
                !image.capture.admission.MatchesSourceDigest(image.original_sha256))
                throw std::runtime_error("Framework bundle WUGE admission provenance is invalid");
            const auto payload_offset = m.U64();
            const auto payload_size = m.U64();
            if (payload_offset > view_size_ ||
                payload_size > view_size_ - payload_offset)
                throw std::runtime_error("Framework bundle payload out of range");
            if (!image.capture.allocation_size ||
                image.capture.allocation_size > UINT64_MAX - (kAlignment - 1) ||
                image.canonical_offset % kAlignment ||
                image.canonical_offset > arena_size ||
                payload_size != ((image.capture.allocation_size + kAlignment - 1) / kAlignment) * kAlignment ||
                payload_size % kAlignment != 0 || payload_offset % kAlignment != 0 ||
                payload_size > arena_size ||
                image.canonical_offset > arena_size - payload_size ||
                payload_offset < manifest_offset + manifest_size ||
                payload_offset > UINT64_MAX - payload_size)
                throw std::runtime_error("Prepared image payload is not directly mappable");
            for (const auto& segment : image.capture.segments) {
                if (segment.address > image.capture.allocation_size ||
                    segment.memory_size > image.capture.allocation_size - segment.address ||
                    segment.file_size > segment.memory_size)
                    throw std::runtime_error("Prepared image contains an invalid segment range");
            }
            for (const auto& fixup : image.capture.fixups) {
                if (fixup.offset > image.capture.allocation_size ||
                    sizeof(std::uint64_t) > image.capture.allocation_size - fixup.offset)
                    throw std::runtime_error("Prepared image contains an invalid fixup range");
            }
            for (const auto site : image.capture.trap_sites)
                if (site >= image.capture.allocation_size)
                    throw std::runtime_error("Prepared image contains an invalid trap site");
            for (const auto initializer : image.capture.initializers)
                if (initializer >= image.capture.allocation_size)
                    throw std::runtime_error("Prepared image contains an invalid initializer");
            for (const auto& thunk : image.capture.thunk_sites)
                if (!thunk.thunk_size || thunk.site_offset >= image.capture.allocation_size ||
                    thunk.thunk_offset > image.capture.allocation_size ||
                    thunk.thunk_size > image.capture.allocation_size - thunk.thunk_offset)
                    throw std::runtime_error("Prepared image contains an invalid thunk range");
            if (std::ranges::find(image_names, image.name) != image_names.end())
                throw std::runtime_error("Framework bundle contains duplicate image names");
            image_names.push_back(image.name);
            payload_ranges.emplace_back(payload_offset, payload_offset + payload_size);
            guest_ranges.emplace_back(image.canonical_offset,
                image.canonical_offset + payload_size);
            image.payload_offset = payload_offset;
            image.payload_size = payload_size;
            image.materialized = false;
            parsed.images.push_back(std::move(image));
        }
        if (m.pos != m.size)
            throw std::runtime_error("Framework bundle manifest has trailing data");
        const auto reject_overlaps = [](auto& ranges, const char* message) {
            std::ranges::sort(ranges);
            for (size_t index = 1; index < ranges.size(); ++index)
                if (ranges[index].first < ranges[index - 1].second)
                    throw std::runtime_error(message);
        };
        reject_overlaps(payload_ranges, "Framework bundle payload ranges overlap");
        reject_overlaps(guest_ranges, "Framework bundle guest image ranges overlap");
        data_ = std::move(parsed);
        return true;
    } catch (const std::exception& failure) {
        error = winand::decode_text(failure.what());
        Close();
        return false;
    }
}

} // namespace winand::elf
