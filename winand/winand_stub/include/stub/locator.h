#pragma once

#include "stub/args.h"

#include <filesystem>
#include <optional>
#include <string>

namespace winand::stub {

struct ConfigPaths {
    explicit ConfigPaths(const std::filesystem::path& exe);

    std::optional<std::filesystem::path> working_config;
    std::optional<std::filesystem::path> working_generated;
    std::filesystem::path executable_config;
    std::filesystem::path executable_generated;
};

struct LocateResult {
    std::optional<std::filesystem::path> folder;
    std::wstring error;
};

LocateResult LocateConfiguredRuntime(const CommandLine& cmd, const ConfigPaths& paths);

bool CreateAppConfig(const std::filesystem::path& file);
bool SaveRuntime(const std::filesystem::path& file, const std::filesystem::path& folder);

} // namespace winand::stub
