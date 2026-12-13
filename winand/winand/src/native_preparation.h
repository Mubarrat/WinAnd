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

// Captures an app bundle (canonical pre-initializer snapshots of the given
// APK native libraries at the app arena base) by restoring the prebuilt
// staging framework bundle and capturing only the APK libraries. Returns
// empty when no staged system or capture tool is available (caller falls
// back to pristine loading); throws on capture failure.
std::vector<char> CaptureAppBundle(std::span<const AppBundleLibrary> libraries);
}
