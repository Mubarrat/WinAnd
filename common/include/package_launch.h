#pragma once

#include <windows.h>

#include <cstdint>

// V1 is a synchronous Windows ABI. Strings are null-terminated UTF-16.
// All pointers remain valid until WinAndLaunchPackagesV1 returns.
struct WinAndPackageV1 {
    const wchar_t* name;
    const void* data;
    std::uint64_t size;
};

using WinAndLaunchPackagesV1Fn = int (WINAPI*)(
    HINSTANCE instance, const wchar_t* host_exe, const wchar_t* runtime_folder,
    std::uint32_t package_count, const WinAndPackageV1* packages,
    int argc, const wchar_t* const* argv);
