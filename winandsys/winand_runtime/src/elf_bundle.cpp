#include "elf_bundle.h"

#include "encoding.h"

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
// translation into generation-owned executable shadows.
constexpr std::uint32_t kFormatVersion = 8;
constexpr std::uint32_t kMinReadableVersion = 8;
constexpr std::uint32_t kHeaderSize = 128;
constexpr std::uint64_t kAlignment = 64 * 1024;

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

bool WriteFrameworkBundle(const BundleData& bundle,
                          const std::filesystem::path& output_path,
                          std::wstring& error) {
    try {
        const auto build_manifest =
            [&bundle](const std::vector<std::uint64_t>& payload_offsets) {
            Writer manifest;
            for (size_t index = 0; index < bundle.images.size(); ++index) {
                const auto& image = bundle.images[index];
                if (!image.capture.admission.IsValid() ||
                    !image.capture.admission.MatchesSourceDigest(image.original_sha256))
                    throw std::runtime_error("Framework bundle image lacks source-bound WUGE admission");
                manifest.Str(image.name);
                manifest.Str(image.guest_path);
                manifest.Raw(image.original_sha256.data(), 32);
                manifest.Raw(image.snapshot_sha256.data(), 32);
                manifest.U64(image.canonical_offset);
                manifest.U64(image.capture.capture_base);
                manifest.U64(image.capture.allocation_size);
                manifest.U32(static_cast<std::uint32_t>(image.capture.tls_module_id));
                manifest.U32(image.uses_bionic ? 1 : 0); // recorded uses_bionic flag
                manifest.U64(image.capture.tls_size);
                manifest.U64(image.capture.tls_initialized_size);
                manifest.U64(image.capture.tls_alignment);
                manifest.U64(image.capture.tls_segment_address);
                manifest.I64(image.capture.entry_point_offset == UINT64_MAX
                    ? -1 : static_cast<std::int64_t>(image.capture.entry_point_offset));
                manifest.I64(image.capture.program_headers_offset == UINT64_MAX
                    ? -1 : static_cast<std::int64_t>(image.capture.program_headers_offset));
                manifest.U16(image.capture.program_header_entry_size);
                manifest.U16(image.capture.program_header_count);
                manifest.U32(static_cast<std::uint32_t>(image.dependencies.size()));
                for (const auto& dep : image.dependencies) manifest.Str(dep);
                manifest.U32(static_cast<std::uint32_t>(image.capture.segments.size()));
                for (const auto& segment : image.capture.segments) {
                    manifest.U64(segment.address);
                    manifest.U64(segment.memory_size);
                    manifest.U64(segment.file_size);
                    manifest.U64(segment.file_offset);
                    manifest.U32(segment.protection);
                    manifest.U32(0);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.fixups.size()));
                for (const auto& fixup : image.capture.fixups) {
                    manifest.U64(fixup.offset);
                    manifest.U32(static_cast<std::uint32_t>(fixup.kind));
                    manifest.U32(fixup.aux);
                    manifest.U64(fixup.extra);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.trap_sites.size()));
                for (const auto site : image.capture.trap_sites) manifest.U64(site);
                manifest.U32(static_cast<std::uint32_t>(image.capture.initializers.size()));
                for (const auto init : image.capture.initializers) manifest.U64(init);
                manifest.U32(static_cast<std::uint32_t>(image.capture.functions.size()));
                for (const auto& sym : image.capture.functions) {
                    manifest.Str(sym.name);
                    manifest.U64(sym.offset);
                    manifest.U64(sym.size);
                }
                manifest.U32(static_cast<std::uint32_t>(
                    image.capture.guest_code_ranges.size()));
                for (const auto& range : image.capture.guest_code_ranges) {
                    if (!range.size || range.offset > image.capture.allocation_size ||
                        range.size > image.capture.allocation_size - range.offset)
                        throw std::runtime_error("Invalid captured WUGE guest code range");
                    manifest.U64(range.offset);
                    manifest.U64(range.size);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.objects.size()));
                for (const auto& sym : image.capture.objects) {
                    manifest.Str(sym.name);
                    manifest.U64(sym.offset);
                    manifest.U64(sym.size);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.tls_symbols.size()));
                for (const auto& sym : image.capture.tls_symbols) {
                    manifest.Str(sym.first);
                    manifest.U64(sym.second);
                }
                manifest.U32(static_cast<std::uint32_t>(image.capture.import_names.size()));
                for (const auto& name : image.capture.import_names) manifest.Str(name);
                manifest.U32(static_cast<std::uint32_t>(image.capture.thunk_sites.size()));
                for (const auto& thunk : image.capture.thunk_sites) {
                    manifest.U64(thunk.site_offset);
                    manifest.U64(thunk.thunk_offset);
                    manifest.U64(thunk.thunk_size);
                }
                manifest.U32(image.capture.admission.PolicyVersion());
                manifest.U32(image.capture.admission.TlsFormatVersion());
                manifest.U32(image.capture.admission.SyscallPlanVersion());
                manifest.U32(image.capture.admission.CoverageFlags());
                manifest.Raw(image.capture.admission.SourceSha256().data(), 32);
                manifest.Raw(image.capture.admission.ExecutableSha256().data(), 32);
                manifest.Raw(image.capture.admission.TlsPayloadSha256().data(), 32);
                manifest.Raw(image.capture.admission.TlsPlanSha256().data(), 32);
                manifest.Raw(image.capture.admission.SyscallPlanSha256().data(), 32);
                manifest.U64(payload_offsets[index]);
                manifest.U64(image.capture.segment_bytes.size());
            }
            return manifest;
        };

        const auto align_up = [](std::uint64_t value) {
            return (value + kAlignment - 1) / kAlignment * kAlignment;
        };
        // Manifest size is offset-independent: build once with placeholder
        // offsets to learn the layout, then rebuild with real offsets.
        const std::vector<std::uint64_t> placeholders(bundle.images.size(), 0);
        const auto sizing_manifest = build_manifest(placeholders);
        std::vector<std::uint64_t> payload_offsets(bundle.images.size(), 0);
        std::uint64_t cursor = align_up(kHeaderSize + sizing_manifest.Size());
        for (size_t i = 0; i < bundle.images.size(); ++i) {
            payload_offsets[i] = cursor;
            cursor = align_up(cursor + bundle.images[i].capture.segment_bytes.size());
        }
        const auto manifest = build_manifest(payload_offsets);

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
        w.bytes.insert(w.bytes.end(), manifest.bytes.begin(), manifest.bytes.end());
        for (size_t i = 0; i < bundle.images.size(); ++i) {
            while (w.Size() < payload_offsets[i]) w.bytes.push_back(0);
            const auto& payload = bundle.images[i].capture.segment_bytes;
            w.bytes.insert(w.bytes.end(), payload.begin(), payload.end());
        }

        std::error_code ec;
        std::filesystem::create_directories(output_path.parent_path(), ec);
        const auto temp_path = std::filesystem::path(output_path.wstring() + L".tmp");
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, temp_path.c_str(), L"wb") != 0 || !file) {
            error = L"Cannot create framework bundle temp file.";
            return false;
        }
        const bool written = std::fwrite(w.bytes.data(), 1, w.bytes.size(), file) ==
            w.bytes.size();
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
    const auto payload = std::span<const char>(
        reinterpret_cast<const char*>(view_ + image.payload_offset),
        static_cast<size_t>(image.payload_size));
    if (BundleSha256(payload) != image.snapshot_sha256) {
        error = L"Framework bundle snapshot hash mismatch.";
        return false;
    }
    image.capture.segment_bytes.assign(payload.begin(), payload.end());
    image.materialized = true;
    return true;
}

FrameworkBundle::~FrameworkBundle() { Close(); }

void FrameworkBundle::Close() noexcept {
    if (map_base_) UnmapViewOfFile(map_base_);
    if (mapping_) CloseHandle(mapping_);
    if (file_) CloseHandle(file_);
    map_base_ = nullptr;
    view_ = nullptr;
    mapping_ = nullptr;
    file_ = nullptr;
    view_size_ = 0;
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
    file_ = CreateFileW(path.c_str(), GENERIC_READ,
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
        error = L"Cannot map framework bundle (Windows error " +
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
    return ParseView(error);
}

bool FrameworkBundle::ParseView(std::wstring& error) {
    try {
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

        BundleData parsed;
        parsed.canonical_base = canonical_base;
        parsed.arena_size = arena_size;
        Reader m{view_ + manifest_offset, static_cast<size_t>(manifest_size)};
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
            image.payload_offset = payload_offset;
            image.payload_size = payload_size;
            image.materialized = false;
            parsed.images.push_back(std::move(image));
        }
        data_ = std::move(parsed);
        return true;
    } catch (const std::exception& failure) {
        error = winand::decode_text(failure.what());
        Close();
        return false;
    }
}

} // namespace winand::elf
