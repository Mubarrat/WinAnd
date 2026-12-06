#include "stub/locator.h"

#include "config.h"
#include "json.h"

#include <windows.h>
#include <objbase.h>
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

ConfigPaths::ConfigPaths(const fs::path& exe) {
    const auto name = exe.filename().wstring();
    const auto manual = name + L".winand.jsonc";
    const auto generated = name + L".winand-generated.json";
    executable_config = exe.parent_path() / manual;
    executable_generated = exe.parent_path() / generated;

    std::error_code error;
    const auto cwd = fs::current_path(error);
    if (!error && !AreSameDirectory(cwd, exe.parent_path())) {
        working_config = cwd / manual;
        working_generated = cwd / generated;
    }
}

LocateResult LocateConfiguredRuntime(const CommandLine& cmd, const ConfigPaths& paths) {
    if (cmd.winandsys_override && !cmd.winandsys_override->empty()) {
        std::error_code error;
        const auto folder = fs::absolute(*cmd.winandsys_override, error);
        if (error)
            return {{}, L"Cannot resolve the runtime folder specified by --winandsys."};
        return {folder, {}};
    }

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

    // A saved selection supplies the runtime for its directory, including when the manual
    // file needs repair. Other config consumers still read the manual file.
    const fs::path* candidates[] = {
        paths.working_generated ? &*paths.working_generated : nullptr,
        paths.working_config ? &*paths.working_config : nullptr,
        &paths.executable_generated,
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
    std::filesystem::path temporary;
    try {
        const auto existing = std::filesystem::exists(file)
            ? JsonDeserializer::Load(file)
            : Value{Value::Object{}};
        if (!std::holds_alternative<Value::Object>(existing.data))
            return false;

        const auto updated = existing.with_string({L"runtime", L"winandsys"}, folder.wstring());
        GUID id{};
        wchar_t suffix[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, 40))
            return false;

        temporary = file;
        temporary += suffix;
        if (JsonSerializer::Save(temporary, updated) &&
            MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
    } catch (const std::runtime_error&) {
        // Preserve the original file if reading, updating, or saving fails.
    }
    if (!temporary.empty())
        DeleteFileW(temporary.c_str());
    return false;
}

bool CreateAppConfig(const std::filesystem::path& file) {
    static constexpr char starter[] =
        "{\n"
        "  // Set this to the folder containing winand_runtime.dll.\n"
        "  \"runtime\": {\n"
        "    // \"winandsys\": \"C:/Path/To/WinAndSys\"\n"
        "  }\n"
        "}\n";
    const HANDLE output = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const DWORD length = sizeof(starter) - 1;
        const bool saved = WriteFile(output, starter, length, &written, nullptr) && written == length;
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
