#include "stub/locator.h"

#include "app_config.h"
#include "config.h"
#include "encoding.h"

#include <windows.h>
#include "stub/app_info.h"

namespace winand::stub {
namespace {

namespace fs = std::filesystem;

LocateResult ReadRuntime(const fs::path& path) {
    std::error_code error;
    const bool exists = fs::exists(path, error);
    if (error)
        return {{}, L"Cannot access configuration file:\n" + path.wstring()};
    if (!exists)
        return {};

    std::wstring parse_error;
    const auto document = load_config(path, &parse_error);
    if (!document)
        return {{}, L"Cannot read configuration file:\n" + path.wstring() + L"\n" + parse_error};

    const auto folder = document->string({L"runtime", L"winandsys"});
    if (!folder || folder->empty())
        return {};
    if (folder->find(L'\0') != folder->npos)
        return {{}, L"Invalid runtime path in configuration file:\n" + path.wstring()};
    return {path.parent_path() / fs::path(*folder), {}};
}

} // namespace

ConfigPaths::ConfigPaths(const fs::path& exe,
                         const std::optional<fs::path>& explicit_config) {
    if (explicit_config) {
        std::error_code error;
        executable_config = fs::absolute(*explicit_config, error);
        if (error) executable_config = *explicit_config;
        this->explicit_config = true;
        return;
    }
    const auto name = exe.filename().wstring();
    const auto manual = name + L".winand.jsonc";
    executable_config = exe.parent_path() / manual;

    std::error_code error;
    const auto cwd = fs::current_path(error);
    if (!error && !AreSameDirectory(cwd, exe.parent_path())) {
        working_config = cwd / manual;
    }
}

LocateResult LocateConfiguredRuntime(const CommandLine& cmd, const ConfigPaths& paths) {
    if (!cmd.parse_error.empty())
        return {{}, cmd.parse_error};
    LocateResult explicit_config_runtime;
    if (cmd.config_override) {
        std::error_code filesystem_error;
        if (!fs::is_regular_file(paths.executable_config, filesystem_error) || filesystem_error)
            return {{}, L"The --config path must identify an existing JSONC config file:\n" +
                           paths.executable_config.wstring()};
        explicit_config_runtime = ReadRuntime(paths.executable_config);
        if (!explicit_config_runtime.error.empty()) return explicit_config_runtime;
    }
    if (cmd.winandsys_override && !cmd.winandsys_override->empty()) {
        std::error_code error;
        const auto folder = fs::absolute(*cmd.winandsys_override, error);
        if (error)
            return {{}, L"Cannot resolve the runtime folder specified by --winandsys."};
        return {folder, {}};
    }
    if (explicit_config_runtime.folder) return explicit_config_runtime;

    const DWORD service_runtime_size = GetEnvironmentVariableW(L"WINAND_SERVICE_RUNTIME", nullptr, 0);
    if (service_runtime_size) {
        std::wstring folder(service_runtime_size, L'\0');
        const DWORD actual = GetEnvironmentVariableW(L"WINAND_SERVICE_RUNTIME", folder.data(),
                                                     service_runtime_size);
        if (!actual || actual >= service_runtime_size)
            return {{}, L"Cannot read the service runtime directory."};
        folder.resize(actual);
        return {fs::path(folder), {}};
    }

    // A saved selection supplies the runtime for its directory.
    const fs::path* candidates[] = {
        paths.working_config ? &*paths.working_config : nullptr,
        &paths.executable_config,
    };
    for (const auto* candidate : candidates) {
        if (!candidate)
            continue;
        auto result = ReadRuntime(*candidate);
        if (result.folder || !result.error.empty())
            return result;
    }
    return {};
}

bool SaveRuntime(const std::filesystem::path& file, const std::filesystem::path& folder) {
    std::wstring error;
    return save_app_config_string(file, {L"runtime", L"winandsys"}, folder.wstring(), &error);
}

bool CreateAppConfig(const std::filesystem::path& file) {
    const auto starter = encode_text(default_app_config_text(), Encoding::Utf8);
    const HANDLE output = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const DWORD length = static_cast<DWORD>(starter.size());
        const bool saved = WriteFile(output, starter.data(), length, &written, nullptr) && written == length;
        CloseHandle(output);
        if (!saved) {
            DeleteFileW(file.c_str());
            return false;
        }
    } else if (GetLastError() != ERROR_FILE_EXISTS) {
        return false;
    }

    return true;
}

} // namespace winand::stub
