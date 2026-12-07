#pragma once

#include "stub/args.h"
#include "package_file.h"
#include "package_launch.h"

#include <windows.h>

#include <filesystem>
#include <optional>
#include <string>

namespace winand::stub {

class RuntimeHost {
public:
    using LaunchFn = int(__stdcall*)(
        HINSTANCE hInstance,
        const wchar_t* exePath,
        const wchar_t* winAndSysDir,
        int argc,
        const wchar_t* const* argv
    );

    RuntimeHost() = default;
    ~RuntimeHost();

    RuntimeHost(const RuntimeHost&) = delete;
    RuntimeHost& operator=(const RuntimeHost&) = delete;

    RuntimeHost(RuntimeHost&& other) noexcept;
    RuntimeHost& operator=(RuntimeHost&& other) noexcept;

    static std::optional<RuntimeHost> Load(const std::filesystem::path& winandsys_dir, std::wstring& out_error,
                                           bool packages = false);

    int Launch(HINSTANCE hInstance, const CommandLine& cmd,
               std::span<const PackageView> packages = {},
               const WinAndAppMetadataV1* app_metadata = nullptr) const;

private:
    HMODULE module_ = nullptr;
    LaunchFn launch_fn_ = nullptr;
    WinAndLaunchPackagesV1Fn package_fn_ = nullptr;
    WinAndLaunchPackagesV2Fn package_fn_v2_ = nullptr;
    std::filesystem::path winandsys_dir_;
};

} // namespace winand::stub
