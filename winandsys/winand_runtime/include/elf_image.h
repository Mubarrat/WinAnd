#pragma once

#include "elf_export_index.h"
#include "elf_unwind_cfi.h"

#include <array>
#include <span>
#include <optional>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace winand::runtime {
class GuestExecutionAdmissionFactory;
}

namespace winand::elf {

class FrameworkBundle;

// A capability proving that preparation audited this exact source image under
// the current WUGE admission policy and that the executable bytes passed to
// Image are the exact authorized output of that preparation.
class GuestExecutionAdmission final {
public:
    GuestExecutionAdmission() = default;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return policy_version_ == 1 && tls_format_version_ == 7 &&
            syscall_plan_version_ == 3 && coverage_flags_ == 1 &&
            HasDigest(source_sha256_) && HasDigest(executable_sha256_) &&
            HasDigest(tls_payload_sha256_) && HasDigest(tls_plan_sha256_) &&
            HasDigest(syscall_plan_sha256_);
    }

    [[nodiscard]] bool MatchesSourceDigest(
        const std::array<unsigned char, 32>& digest) const noexcept {
        return IsValid() && source_sha256_ == digest;
    }

    [[nodiscard]] bool MatchesExecutable(std::span<const char> bytes) const noexcept;
    [[nodiscard]] const std::array<unsigned char, 32>& SourceSha256() const noexcept {
        return source_sha256_;
    }
    [[nodiscard]] const std::array<unsigned char, 32>& ExecutableSha256() const noexcept {
        return executable_sha256_;
    }
    [[nodiscard]] const std::array<unsigned char, 32>& TlsPayloadSha256() const noexcept {
        return tls_payload_sha256_;
    }
    [[nodiscard]] const std::array<unsigned char, 32>& TlsPlanSha256() const noexcept {
        return tls_plan_sha256_;
    }
    [[nodiscard]] const std::array<unsigned char, 32>& SyscallPlanSha256() const noexcept {
        return syscall_plan_sha256_;
    }
    [[nodiscard]] std::uint32_t PolicyVersion() const noexcept { return policy_version_; }
    [[nodiscard]] std::uint32_t TlsFormatVersion() const noexcept { return tls_format_version_; }
    [[nodiscard]] std::uint32_t SyscallPlanVersion() const noexcept { return syscall_plan_version_; }
    [[nodiscard]] std::uint32_t CoverageFlags() const noexcept { return coverage_flags_; }

private:
    [[nodiscard]] static constexpr bool HasDigest(
        const std::array<unsigned char, 32>& digest) noexcept {
        for (const auto byte : digest)
            if (byte != 0) return true;
        return false;
    }

    friend class winand::runtime::GuestExecutionAdmissionFactory;
    friend class FrameworkBundle;

    std::uint32_t policy_version_ = 0;
    std::uint32_t tls_format_version_ = 0;
    std::uint32_t syscall_plan_version_ = 0;
    std::uint32_t coverage_flags_ = 0;
    std::array<unsigned char, 32> source_sha256_{};
    std::array<unsigned char, 32> executable_sha256_{};
    std::array<unsigned char, 32> tls_payload_sha256_{};
    std::array<unsigned char, 32> tls_plan_sha256_{};
    std::array<unsigned char, 32> syscall_plan_sha256_{};
};

// Resolve a defined local ELF function from the original file's section
// symbol table against an already mapped image. This is intended for
// runtime adapters that need implementation symbols omitted from .dynsym;
// it does not add local symbols to the guest dependency namespace.
// Prints aggregate restore-constructor phase totals when
// WINAND_PROFILE_ELF_PHASES=1 (diagnostic aid; no-op otherwise).
void PrintPhaseTotalsIfRequested();

// Loads a trusted x86-64 ELF shared object. The optional resolver supplies
// System V function addresses and dynamic TLS definitions for named imports.
class Image {
public:
    using ResolveFunction = std::function<void*(std::string_view)>;
    using LoadDependency = std::function<void(std::string_view)>;
    using ReportMissingImport = std::function<void(std::string_view)>;
    struct TlsSymbol {
        std::uint64_t module;
        std::uint64_t offset;
        std::uint64_t block_size;
    };
    using ResolveTls = std::function<std::optional<TlsSymbol>(std::string_view)>;
    enum class Initialization { immediate, deferred };
    enum class SyscallEncoding { original, prepared };
    struct PreparedTlsPatch {
        uint64_t address, thunk_address;
        bool fs;
        // WATLS005 templates resolve GuestThreadState through the documented
        // Windows TLS API. helper_offset marks the process-local absolute
        // helper-address placeholder bound by the loader.
        bool api_lookup = false;
        bool segment_base = false;
        unsigned helper_offset = 0;
        unsigned index_offset, slot_offset;
        std::array<unsigned char, 15> expected{};
        std::array<unsigned char, 15> replacement{};
        std::array<unsigned char, 256> thunk{};
        unsigned expected_size = 0;
        unsigned replacement_size = 0;
        unsigned thunk_size = 0;
    };
    struct FusedSyscallSite {
        std::uint64_t address;
        std::uint32_t number;
    };
    // Post-load snapshot of a mapped image, captured after relocations and
    // loader metadata setup but before initializers run. Guest-relative pointers
    // are correct at the canonical base; process-local values are recorded
    // as fixups and rebound by Restore().
    enum class SnapshotFixupKind : std::uint32_t {
        kHostFunction = 1,  // 8-byte host import address (via resolver name in aux index)
        kTlsLookup = 8,     // 8-byte GuestThreadState API helper address
        kDispatcher = 4,    // 8-byte fused-syscall dispatcher address
        kGuestPointer = 5,  // 8-byte absolute pointer into own image; delta-applied
        kTlsModule = 6,     // 8-byte DTPMOD module ID; delta-applied (aux = recorded ID)
    };
    struct SnapshotFixup {
        std::uint64_t offset = 0;       // guest offset of the field
        SnapshotFixupKind kind = SnapshotFixupKind::kHostFunction;
        std::uint32_t aux = 0;          // symbol-table index for kHostFunction
        std::uint64_t extra = 0;        // import addend or TLS-module value
    };
    struct SnapshotSegment {
        std::uint64_t address = 0;      // guest vaddr offset within the image
        std::uint64_t memory_size = 0;
        std::uint64_t file_size = 0;
        std::uint64_t file_offset = 0;
        std::uint32_t protection = 0;   // PAGE_* value
    };
    struct SnapshotCapture {
        // Process bindings may only target writable data, never a source-code page.
        bool IsWritableFixup(std::uint64_t offset) const noexcept;

        std::uint64_t capture_base = 0;  // absolute base the snapshot was taken at
        std::uint64_t allocation_size = 0;
        std::vector<SnapshotSegment> segments;
        std::vector<char> segment_bytes;  // concatenated mem_size bytes per segment
        // Parsed .eh_frame programs are part of the offline-prepared artifact.
        // Runtime restore must not walk and decode every FDE again.
        std::vector<detail::EhFrameCfiProgram> unwind_programs;
        std::shared_ptr<const void> unwind_mapping_owner;
        std::vector<SnapshotFixup> fixups;
        std::vector<std::uint64_t> trap_sites;  // guest offsets to register as VEH traps
        // Shadow-PC map: (guest site offset, thunk guest offset, thunk size)
        // for every emitted thunk, so restore can re-register them.
        struct ThunkSite {
            std::uint64_t site_offset = 0;
            std::uint64_t thunk_offset = 0;
            std::uint64_t thunk_size = 0;
        };
        std::vector<ThunkSite> thunk_sites;
        std::vector<std::uint64_t> initializers;  // guest offsets
        struct SymbolInfo {
            std::string name;
            std::uint64_t offset = 0;
            std::uint64_t size = 0;
        };
        std::vector<SymbolInfo> functions;
        // Non-exported executable entry ranges discovered from ELF symbol or
        // unwind metadata. These do not enter the public symbol index, but do
        // receive lazy WUGE preparation and generation-aware dispatch after
        // bundle restore.
        struct GuestCodeRange {
            std::uint64_t offset = 0;
            std::uint64_t size = 0;
        };
        std::vector<GuestCodeRange> guest_code_ranges;
        std::vector<SymbolInfo> objects;
        std::vector<std::pair<std::string, std::uint64_t>> tls_symbols;
        std::uint64_t entry_point_offset = UINT64_MAX;
        std::uint64_t program_headers_offset = UINT64_MAX;
        std::uint16_t program_header_entry_size = 0;
        std::uint16_t program_header_count = 0;
        std::uint64_t tls_size = 0;
        std::uint64_t tls_initialized_size = 0;
        std::uint64_t tls_alignment = 0;
        std::uint64_t tls_segment_address = 0;
        std::uint64_t tls_module_id = 0;  // builder-process ID, frozen in manifest
        // Import names by symbol-table index, for kHostFunction fixups.
        std::vector<std::string> import_names;
        GuestExecutionAdmission admission;
    };
    static std::vector<std::string> NeededLibraries(std::span<const char> bytes);
    explicit Image(std::span<const char> file, GuestExecutionAdmission admission,
                   ResolveFunction resolve = {},
                   LoadDependency load_dependency = {}, std::string_view guest_path = {},
                   ReportMissingImport report_missing = {},
                   Initialization initialization = Initialization::immediate,
                   ResolveTls resolve_tls = {},
                   std::span<const std::uint64_t> gs_sites = {},
                   std::span<const std::uint64_t> syscall_sites = {},
                   std::span<const std::uint64_t> fs_sites = {},
                   SyscallEncoding syscall_encoding = SyscallEncoding::original,
                   std::span<const PreparedTlsPatch> prepared_tls = {},
                   std::span<const FusedSyscallSite> fused_syscalls = {},
                   bool syscall_direct = false,
                   std::optional<std::uint64_t> preferred_base = std::nullopt,
                   SnapshotCapture* capture = nullptr);
    // Restore an image from a SnapshotCapture taken by a prior load. The
    // allocation must land exactly at restore_base; intra-image absolute
    // pointers are delta-adjusted by (restore_base - capture_base), and
    // DTPMOD slots use tls_delta (live TLS ID minus recorded ID, uniform
    // within one bundle). Host imports, TLS displacements, dispatcher,
    // traps, and TLS module registration are rebound for this process.
    // tls_delta is in/out: on entry the caller's known delta for this
    // bundle (INT64_MIN = unknown; derived from this image's own
    // registration when the image has TLS); on exit the effective delta.
    Image(std::string_view guest_path, const SnapshotCapture& snapshot,
          const std::array<unsigned char, 32>& original_sha256,
          std::uint64_t restore_base, ResolveFunction resolve,
          ResolveTls resolve_tls, Initialization initialization,
          bool syscall_direct, std::uint64_t recorded_tls_module,
          std::int64_t& tls_delta, ReportMissingImport report_missing = {},
          std::uint64_t preassigned_tls_module = 0, bool flush_immediate = true,
          void* mapped_image = nullptr);
    ~Image();
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    void* FindFunction(std::string_view name) const;
    void Initialize();
    // Process metadata is populated only when the ELF entry point and its
    // program-header table are mapped from the input image.
    void* EntryPoint() const noexcept { return entry_point_; }
    void* ProgramHeaders() const noexcept { return program_headers_; }
    std::uint16_t ProgramHeaderEntrySize() const noexcept { return program_header_entry_size_; }
    std::uint16_t ProgramHeaderCount() const noexcept { return program_header_count_; }
    void PublishDebugMapping(std::string_view host_path) noexcept;
    void* FindSymbol(std::string_view name) const;
    std::optional<TlsSymbol> FindTlsSymbol(std::string_view name) const;
    void* MappingBase() const noexcept { return memory_; }
    std::uint64_t MappingSize() const noexcept { return memory_size_; }
    [[nodiscard]] bool IsExecutionAdmitted() const noexcept {
        return admission_.IsValid();
    }
    struct AddressInfo {
        const char* path;
        void* base;
        const char* symbol_name;
        void* symbol_address;
    };
    bool DescribeAddress(const void* address, AddressInfo& result) const noexcept;

private:
    void Release() noexcept;
    // Registers one shadow thunk (guest site at `site_offset` within this
    // image, emitted at guest offset `thunk_offset`) for shadow-PC
    // reconstruction; also records it into `capture` when non-null.
    void RegisterThunkRange(std::uint64_t site_offset, std::uint64_t thunk_offset,
                            std::uint64_t size, SnapshotCapture* capture);
    struct Symbol {
        std::string name;
        void* address;
        std::uint64_t size;
    };
    void* memory_ = nullptr;
    std::uint64_t memory_size_ = 0;
    bool memory_mapped_ = false;
    GuestExecutionAdmission admission_{};
    void* entry_point_ = nullptr;
    void* program_headers_ = nullptr;
    std::uint16_t program_header_entry_size_ = 0;
    std::uint16_t program_header_count_ = 0;
    std::uint64_t tls_module_ = 0;
    std::uint64_t tls_size_ = 0;
    std::vector<std::pair<std::string, std::uint64_t>> tls_symbols_;
    // Registered shadow-thunk ranges (absolute begin, size) for Release().
    std::vector<std::pair<std::uintptr_t, std::size_t>> thunk_ranges_;
    bool registered_ = false;
    bool phdrs_registered_ = false;
    bool debug_published_ = false;
    std::string path_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> load_ranges_;
    std::vector<Symbol> functions_;
    std::vector<std::pair<void*, std::uint64_t>> guest_code_ranges_;
    std::vector<Symbol> objects_;
    ExportIndex function_index_, object_index_, tls_index_;
    std::vector<std::uintptr_t> initializers_;
    std::vector<std::uintptr_t> syscall_traps_;
};

} // namespace winand::elf
