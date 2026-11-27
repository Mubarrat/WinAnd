#include "stub/runtime_command.h"

#include "encoding.h"
#include "json.h"

#include <windows.h>

#include <memory>
#include <stdexcept>

namespace winand::stub {
namespace {

namespace fs = std::filesystem;

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, CloseHandleDeleter>;

bool IsOtherExecutable(const fs::path& candidate, const fs::path& app) {
    std::error_code error;
    return fs::is_regular_file(candidate, error) && !fs::equivalent(candidate, app, error);
}

fs::path FindWinAnd(const fs::path& app) {
    const auto sibling = app.parent_path() / L"winand.exe";
    if (IsOtherExecutable(sibling, app))
        return sibling;

    const DWORD length = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!length)
        return {};
    std::wstring path(length, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"PATH", path.data(), length);
    if (!copied || copied >= length)
        return {};
    path.resize(copied);

    std::wstring_view remaining(path);
    while (!remaining.empty()) {
        const auto separator = remaining.find(L';');
        auto entry = remaining.substr(0, separator);
        if (entry.size() >= 2 && entry.front() == L'"' && entry.back() == L'"')
            entry = entry.substr(1, entry.size() - 2);
        const fs::path directory(entry);
        if (directory.is_absolute()) {
            const auto candidate = directory / L"winand.exe";
            if (IsOtherExecutable(candidate, app))
                return candidate;
        }
        if (separator == remaining.npos)
            break;
        remaining.remove_prefix(separator + 1);
    }
    return {};
}

std::wstring QuotePath(const fs::path& path) {
    auto argument = path.wstring();
    const auto last = argument.find_last_not_of(L'\\');
    const auto trailing_slashes = last == argument.npos ? argument.size() : argument.size() - last - 1;
    argument.append(trailing_slashes, L'\\');
    return L'"' + argument + L'"';
}

} // namespace

RuntimeCommand::RuntimeCommand(const fs::path& app) : executable_(FindWinAnd(app)) {}

std::optional<std::string> RuntimeCommand::Run(std::wstring arguments) const {
    if (executable_.empty())
        return std::nullopt;
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!CreatePipe(&read, &write, &security, 0))
        return std::nullopt;
    const UniqueHandle output(read);
    UniqueHandle child_output(write);
    if (!SetHandleInformation(output.get(), HANDLE_FLAG_INHERIT, 0))
        return std::nullopt;

    const auto null_device = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (null_device == INVALID_HANDLE_VALUE)
        return std::nullopt;
    const UniqueHandle input(null_device);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input.get();
    startup.hStdOutput = child_output.get();
    startup.hStdError = child_output.get();
    PROCESS_INFORMATION process{};
    auto command = QuotePath(executable_) + L' ' + arguments;
    if (!CreateProcessW(executable_.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return std::nullopt;

    const UniqueHandle process_handle(process.hProcess);
    const UniqueHandle thread_handle(process.hThread);
    child_output.reset();

    std::string bytes;
    char buffer[4096];
    DWORD count = 0;
    while (ReadFile(output.get(), buffer, sizeof(buffer), &count, nullptr) && count) {
        if (bytes.size() + count > 1024 * 1024)
            return std::nullopt;
        bytes.append(buffer, count);
    }

    DWORD status = 0;
    if (WaitForSingleObject(process_handle.get(), INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(process_handle.get(), &status) || status != 0)
        return std::nullopt;
    return bytes;
}

RuntimeCatalog RuntimeCommand::List() const {
    if (executable_.empty())
        return {{}, {}, L"winand.exe could not be found next to this app or on PATH."};
    const auto bytes = Run(L"runtime list --json");
    if (!bytes)
        return {{}, {}, L"Could not read the registered runtimes. Check 'winand runtime list'."};

    try {
        const auto document = JsonDeserializer::Deserialize(decode_text(*bytes, Encoding::Utf8));
        const auto* entries = document.lookup({L"folders"});
        const auto* folders = entries ? std::get_if<Value::Array>(&entries->data) : nullptr;
        if (!folders)
            throw std::runtime_error("Missing runtime folders");

        RuntimeCatalog catalog;
        const auto preferred = document.string({L"preferred"});
        for (const auto& entry : *folders) {
            const auto folder = entry.string({});
            if (!folder || folder->find(L'\0') != folder->npos || !fs::path(*folder).is_absolute())
                throw std::runtime_error("Invalid runtime folder");
            if (preferred == folder)
                catalog.preferred = catalog.folders.size();
            catalog.folders.emplace_back(*folder);
        }
        return catalog;
    } catch (const std::runtime_error&) {
        return {{}, {}, L"winand.exe returned an invalid runtime list."};
    }
}

bool RuntimeCommand::MarkDefault(const fs::path& folder) const {
    return Run(L"runtime default " + QuotePath(folder)).has_value();
}

} // namespace winand::stub
