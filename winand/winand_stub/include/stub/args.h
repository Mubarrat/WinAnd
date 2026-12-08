#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::stub {

struct CommandLine {
    std::filesystem::path exe_path;
    std::optional<std::filesystem::path> winandsys_override;
    std::optional<std::filesystem::path> config_override;
    std::wstring parse_error;
    std::vector<std::wstring> raw_args;
    std::vector<const wchar_t*> argv_ptrs;

    static CommandLine ParseCurrentProcess();
};

} // namespace winand::stub
