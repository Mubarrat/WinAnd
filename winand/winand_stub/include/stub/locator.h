#pragma once

#include "stub/args.h"

#include <filesystem>
#include <optional>
#include <string>

namespace winand::stub {

struct ConfigPaths {
    explicit ConfigPaths(const std::filesystem::path& exe,
                         const std::optional<std::filesystem::path>& explicit_config = std::nullopt);

    std::optional<std::filesystem::path> working_config;
    std::filesystem::path executable_config;
    bool explicit_config = false;
};

struct LocateResult {
    std::optional<std::filesystem::path> folder;
    std::wstring error;
};

LocateResult LocateConfiguredRuntime(const CommandLine& cmd, const ConfigPaths& paths);

bool CreateAppConfig(const std::filesystem::path& file);
bool SaveRuntime(const std::filesystem::path& file, const std::filesystem::path& folder);

} // namespace winand::stub
