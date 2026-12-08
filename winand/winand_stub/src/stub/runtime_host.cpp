#include "stub/runtime_host.h"

#include <system_error>
#include <utility>

namespace winand::stub {
namespace {

class ScopedAppConfigEnvironment {
public:
    explicit ScopedAppConfigEnvironment(const std::optional<std::filesystem::path>& path) {
        if (!path) return;
        constexpr wchar_t name[] = L"WINAND_APP_CONFIG";
        const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
        if (required) {
            previous_.resize(required);
            const DWORD copied = GetEnvironmentVariableW(name, previous_.data(), required);
            if (!copied || copied >= required)
                throw std::system_error(GetLastError(), std::system_category(),
                                        "Cannot read previous WINAND_APP_CONFIG");
            previous_.resize(copied);
            had_previous_ = true;
        } else if (GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            throw std::system_error(GetLastError(), std::system_category(),
                                    "Cannot inspect WINAND_APP_CONFIG");
        }
        if (!SetEnvironmentVariableW(name, path->c_str()))
            throw std::system_error(GetLastError(), std::system_category(),
                                    "Cannot set WINAND_APP_CONFIG");
        active_ = true;
    }

    ~ScopedAppConfigEnvironment() {
        if (active_)
            SetEnvironmentVariableW(L"WINAND_APP_CONFIG", had_previous_ ? previous_.c_str() : nullptr);
    }

    ScopedAppConfigEnvironment(const ScopedAppConfigEnvironment&) = delete;
    ScopedAppConfigEnvironment& operator=(const ScopedAppConfigEnvironment&) = delete;

private:
    std::wstring previous_;
    bool had_previous_ = false;
    bool active_ = false;
};

} // namespace

RuntimeHost::~RuntimeHost() {
    if (module_) {
        FreeLibrary(module_);
    }
}

RuntimeHost::RuntimeHost(RuntimeHost&& other) noexcept
    : module_(std::exchange(other.module_, nullptr)),
      launch_fn_(std::exchange(other.launch_fn_, nullptr)),
      package_fn_(std::exchange(other.package_fn_, nullptr)),
      package_fn_v2_(std::exchange(other.package_fn_v2_, nullptr)),
      winandsys_dir_(std::move(other.winandsys_dir_)) {}

RuntimeHost& RuntimeHost::operator=(RuntimeHost&& other) noexcept {
    if (this != &other) {
        if (module_) FreeLibrary(module_);
        module_ = std::exchange(other.module_, nullptr);
        launch_fn_ = std::exchange(other.launch_fn_, nullptr);
        package_fn_ = std::exchange(other.package_fn_, nullptr);
        package_fn_v2_ = std::exchange(other.package_fn_v2_, nullptr);
        winandsys_dir_ = std::move(other.winandsys_dir_);
    }
    return *this;
}

std::optional<RuntimeHost> RuntimeHost::Load(const std::filesystem::path& winandsys_dir, std::wstring& out_error,
                                             bool packages) {
    const auto dll_path = winandsys_dir / L"winand_runtime.dll";

    // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR lets winand_runtime.dll resolve sibling DLLs
    // (libbionic-win.dll, winand_framework.dll, ANGLE) inside winandsys_dir automatically.
    HMODULE mod = LoadLibraryExW(
        dll_path.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
    );
    if (!mod) {
        const auto code = GetLastError();
        out_error = L"Failed to load winand_runtime.dll (Windows error " + std::to_wstring(code) +
            L"):\n" + dll_path.wstring();
        return std::nullopt;
    }

    auto fn = reinterpret_cast<LaunchFn>(GetProcAddress(mod, "WinAndLaunch"));
    auto package_fn_v2 = reinterpret_cast<WinAndLaunchPackagesV2Fn>(GetProcAddress(mod, "WinAndLaunchPackagesV2"));
    auto package_fn = reinterpret_cast<WinAndLaunchPackagesV1Fn>(GetProcAddress(mod, "WinAndLaunchPackagesV1"));
    if (!package_fn)
        package_fn = reinterpret_cast<WinAndLaunchPackagesV1Fn>(GetProcAddress(mod, "WinAndLaunchV1"));
    if (packages ? !package_fn : !fn) {
        FreeLibrary(mod);
        out_error = std::wstring(packages ? L"This runtime does not support WinAnd package launch V1:\n"
                                          : L"Missing required export 'WinAndLaunch' in:\n") + dll_path.wstring();
        return std::nullopt;
    }

    RuntimeHost host;
    host.module_ = mod;
    host.launch_fn_ = fn;
    host.package_fn_ = package_fn;
    host.package_fn_v2_ = package_fn_v2;
    host.winandsys_dir_ = winandsys_dir;
    return host;
}

int RuntimeHost::Launch(HINSTANCE hInstance, const CommandLine& cmd, std::span<const PackageView> packages,
                        const WinAndAppMetadataV1* app_metadata) const {
    const ScopedAppConfigEnvironment app_config_environment(cmd.config_override);
    if (!packages.empty()) {
        std::vector<WinAndPackageV1> inputs;
        inputs.reserve(packages.size());
        for (const auto& package : packages)
            inputs.push_back({package.name.c_str(), package.bytes.data(), package.bytes.size()});
        if (app_metadata) {
            if (!package_fn_v2_)
                return ERROR_REVISION_MISMATCH;
            return package_fn_v2_(hInstance, cmd.exe_path.c_str(), winandsys_dir_.c_str(),
                                  static_cast<std::uint32_t>(inputs.size()), inputs.data(), app_metadata,
                                  static_cast<int>(cmd.argv_ptrs.size()), cmd.argv_ptrs.data());
        }
        return package_fn_(hInstance, cmd.exe_path.c_str(), winandsys_dir_.c_str(),
                           static_cast<std::uint32_t>(inputs.size()), inputs.data(),
                           static_cast<int>(cmd.argv_ptrs.size()), cmd.argv_ptrs.data());
    }
    return launch_fn_(
        hInstance,
        cmd.exe_path.c_str(),
        winandsys_dir_.c_str(),
        static_cast<int>(cmd.argv_ptrs.size()),
        cmd.argv_ptrs.data()
    );
}

} // namespace winand::stub
