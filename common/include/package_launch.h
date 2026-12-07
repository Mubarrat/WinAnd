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

// Optional Android manifest identity for package launches that do not come
// from a packaged WinAnd executable with version-resource metadata.
struct WinAndAppMetadataV1 {
    const wchar_t* package_id;
    const wchar_t* launcher_activity;
    const wchar_t* application_class;
    std::uint32_t application_theme;
    std::uint32_t activity_theme;
    std::uint32_t target_sdk_version;
};

using WinAndLaunchPackagesV1Fn = int (WINAPI*)(
    HINSTANCE instance, const wchar_t* host_exe, const wchar_t* runtime_folder,
    std::uint32_t package_count, const WinAndPackageV1* packages,
    int argc, const wchar_t* const* argv);

using WinAndLaunchPackagesV2Fn = int (WINAPI*)(
    HINSTANCE instance, const wchar_t* host_exe, const wchar_t* runtime_folder,
    std::uint32_t package_count, const WinAndPackageV1* packages,
    const WinAndAppMetadataV1* app_metadata, int argc, const wchar_t* const* argv);
