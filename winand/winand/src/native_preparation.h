#pragma once

#include <span>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace winand::cli {
using ElfFunctionRanges = std::vector<std::pair<uint64_t, uint64_t>>;

ElfFunctionRanges ReadElfFunctionRanges(std::wstring_view llvm_objdump,
                                         const std::filesystem::path& elf);
// Parses llvm-readobj --unwind and --symbols output. Zero-sized local
// STT_NOTYPE labels in executable .text sections are bounded by the next
// symbol in that section when no unwind range covers the label.
ElfFunctionRanges ParseElfFunctionRanges(std::string_view unwind_output,
                                        std::string_view symbol_output);
bool IsAddressInElfFunctionRange(const ElfFunctionRanges& ranges, uint64_t address);

struct PreparedSyscalls {
    std::vector<char> executable;
    std::vector<char> plan;
};

PreparedSyscalls PrepareApkSyscalls(std::span<const char> image, std::span<const char> package);
std::vector<char> PrepareApkTls(std::span<const char> image);

struct AppBundleLibrary {
    std::string name;                 // staged file name, e.g. libfoo.so
    std::vector<char> image;          // original ELF bytes
    std::vector<char> tls_plan;       // .winand-tls.bin contents
    std::vector<char> syscall_plan;   // .winand-syscalls.bin coverage record
    std::vector<char> syscall_image;  // .winand-syscalls.elf when sites were rewritten
};

// Implicitly captures an app bundle during package build using the
// bundled preparation tool when a staged system root is available.
// Set WINAND_CAPTURE_APP_BUNDLE=0 to opt out. Returns empty when
// capture is unavailable (caller falls back to pristine loading);
// throws on capture failure once attempted.
std::vector<char> CaptureAppBundle(std::span<const AppBundleLibrary> libraries);
}
