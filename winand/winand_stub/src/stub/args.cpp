#include "stub/args.h"

#include <windows.h>
#include <shellapi.h>

#include <string_view>

namespace winand::stub {

namespace {

std::filesystem::path QueryCurrentExePath() {
    std::wstring buf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(len);
    return buf;
}

} // namespace

CommandLine CommandLine::ParseCurrentProcess() {
    CommandLine cmd;
    cmd.exe_path = QueryCurrentExePath();

    int argc = 0;
    LPWSTR* raw_argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!raw_argv) {
        return cmd;
    }

    cmd.raw_args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        cmd.raw_args.emplace_back(raw_argv[i]);
    }
    LocalFree(raw_argv);

    bool after_separator = false;
    bool saw_config = false;
    std::vector<bool> consumed(cmd.raw_args.size(), false);
    for (size_t i = 1; i < cmd.raw_args.size(); ++i) {
        const std::wstring_view arg = cmd.raw_args[i];
        if (arg == L"--") {
            after_separator = true;
            continue;
        }
        if (!after_separator && arg == L"--config") {
            if (saw_config) {
                cmd.parse_error = L"Use --config only once.";
                continue;
            }
            saw_config = true;
            if (i + 1 == cmd.raw_args.size() || cmd.raw_args[i + 1] == L"--") {
                cmd.parse_error = L"--config requires a JSONC file path.";
                continue;
            }
            cmd.config_override = std::filesystem::path(cmd.raw_args[i + 1]);
            consumed[i] = true;
            consumed[++i] = true;
            continue;
        }
        if (!after_separator && arg.starts_with(L"--config=")) {
            if (saw_config) {
                cmd.parse_error = L"Use --config only once.";
                continue;
            }
            saw_config = true;
            const auto value = arg.substr(9);
            if (value.empty()) {
                cmd.parse_error = L"--config requires a JSONC file path.";
                continue;
            }
            cmd.config_override = std::filesystem::path(value);
            consumed[i] = true;
            continue;
        }
        if (arg == L"--winandsys" && i + 1 < cmd.raw_args.size()) {
            cmd.winandsys_override = std::filesystem::path(cmd.raw_args[++i]);
        } else if (arg.starts_with(L"--winandsys=")) {
            cmd.winandsys_override = std::filesystem::path(arg.substr(12));
        }
    }

    cmd.argv_ptrs.reserve(cmd.raw_args.size());
    for (size_t i = 0; i < cmd.raw_args.size(); ++i)
        if (!consumed[i]) cmd.argv_ptrs.push_back(cmd.raw_args[i].c_str());

    return cmd;
}

} // namespace winand::stub
