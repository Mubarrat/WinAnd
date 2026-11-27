#pragma once

#include "app_build.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::cli {

struct InstalledApp {
    std::wstring id;
    std::wstring package;
    std::wstring name;
    std::wstring version;
    std::wstring publisher;
    std::filesystem::path executable;
    std::vector<std::wstring> extensions;
    bool system = false;
};

std::filesystem::path InstallDirectory(bool system);
void RequireElevation();
void RegisterInstalledApp(const std::filesystem::path& cli, const std::filesystem::path& exe,
                          const AppMetadata& metadata, bool system);
std::vector<InstalledApp> InstalledApps();
std::optional<InstalledApp> FindInstalledApp(std::wstring_view selector, std::optional<bool> system = {});
void UninstallApp(const InstalledApp& app, const std::filesystem::path& tool);
void ClearAppData(const InstalledApp& app, bool cache_only);

} // namespace winand::cli
