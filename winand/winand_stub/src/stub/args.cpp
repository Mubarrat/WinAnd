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
    cmd.argv_ptrs.reserve(static_cast<size_t>(argc));

    for (int i = 0; i < argc; ++i) {
        cmd.raw_args.emplace_back(raw_argv[i]);
    }
    LocalFree(raw_argv);

    for (const auto& arg : cmd.raw_args) {
        cmd.argv_ptrs.push_back(arg.c_str());
    }

    for (size_t i = 1; i < cmd.raw_args.size(); ++i) {
        const std::wstring_view arg = cmd.raw_args[i];
        if (arg == L"--winandsys" && i + 1 < cmd.raw_args.size()) {
            cmd.winandsys_override = std::filesystem::path(cmd.raw_args[++i]);
        } else if (arg.starts_with(L"--winandsys=")) {
            cmd.winandsys_override = std::filesystem::path(arg.substr(12));
        }
    }

    return cmd;
}

} // namespace winand::stub
