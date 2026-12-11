#pragma once

#include "elf_export_index.h"

#include <array>
#include <span>
#include <optional>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace winand::elf {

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
    struct CodePatch {
        std::uint64_t address;
        std::span<const char> expected;
        std::span<const char> replacement;
    };
    enum class Initialization { immediate, deferred };
    enum class SyscallEncoding { original, prepared };
    struct PreparedTlsPatch {
        uint64_t address, thunk_address;
        bool fs;
        unsigned index_offset, slot_offset;
        std::array<unsigned char, 15> expected{};
        std::array<unsigned char, 15> replacement{};
        std::array<unsigned char, 64> thunk{};
        unsigned expected_size = 0;
        unsigned replacement_size = 0;
        unsigned thunk_size = 0;
    };
    struct FusedSyscallSite {
        std::uint64_t address;
        std::uint32_t number;
    };
    static std::vector<std::string> NeededLibraries(std::span<const char> bytes);
    explicit Image(std::span<const char> file, ResolveFunction resolve = {},
                   LoadDependency load_dependency = {}, std::string_view guest_path = {},
                   ReportMissingImport report_missing = {},
                   Initialization initialization = Initialization::immediate,
                   ResolveTls resolve_tls = {}, std::span<const CodePatch> code_patches = {},
                   std::span<const std::uint64_t> gs_sites = {},
                   std::span<const std::uint64_t> syscall_sites = {},
                   std::span<const std::uint64_t> fs_sites = {},
                   SyscallEncoding syscall_encoding = SyscallEncoding::original,
                   std::span<const PreparedTlsPatch> prepared_tls = {},
                   std::span<const FusedSyscallSite> fused_syscalls = {},
                   bool fs_hardware = false, bool syscall_direct = true);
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
    struct AddressInfo {
        const char* path;
        void* base;
        const char* symbol_name;
        void* symbol_address;
    };
    bool DescribeAddress(const void* address, AddressInfo& result) const noexcept;

private:
    void Release() noexcept;
    struct Symbol {
        std::string name;
        void* address;
        std::uint64_t size;
    };
    void* memory_ = nullptr;
    std::uint64_t memory_size_ = 0;
    void* entry_point_ = nullptr;
    void* program_headers_ = nullptr;
    std::uint16_t program_header_entry_size_ = 0;
    std::uint16_t program_header_count_ = 0;
    std::uint64_t tls_module_ = 0;
    std::uint64_t tls_size_ = 0;
    std::vector<std::pair<std::string, std::uint64_t>> tls_symbols_;
    bool registered_ = false;
    bool phdrs_registered_ = false;
    bool debug_published_ = false;
    std::string path_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> load_ranges_;
    std::vector<Symbol> functions_;
    std::vector<Symbol> objects_;
    ExportIndex function_index_, object_index_, tls_index_;
    std::vector<std::uintptr_t> initializers_;
    std::vector<std::uintptr_t> syscall_traps_;
};

} // namespace winand::elf
