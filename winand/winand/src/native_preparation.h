#pragma once

#include <span>
#include <string>
#include <vector>

namespace winand::cli {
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
    std::vector<char> syscall_plan;   // .winand-syscalls.bin (may be empty)
    std::vector<char> syscall_image;  // .winand-syscalls.elf (may be empty)
};

// Implicitly captures an app bundle during package build using the
// bundled preparation tool when a staged system root is available.
// Set WINAND_CAPTURE_APP_BUNDLE=0 to opt out. Returns empty when
// capture is unavailable (caller falls back to pristine loading);
// throws on capture failure once attempted.
std::vector<char> CaptureAppBundle(std::span<const AppBundleLibrary> libraries);
}
