#pragma once

#include "package_file.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace winand::cli {

enum class ExpansionScan;

struct AppMetadata {
    std::wstring package_id;
    std::wstring launcher_activity;
    std::wstring application_class;
    std::vector<std::wstring> startup_initializers;
    std::uint32_t application_theme = 0;
    std::uint32_t activity_theme = 0;
    std::uint32_t target_sdk_version = 0;
    std::wstring title;
    std::wstring product_name;
    std::wstring company_name;
    std::wstring version;
    std::uint32_t version_code = 0;
    std::vector<char> icon;
    std::vector<std::wstring> extensions;
};

AppMetadata ReadEmbeddedAppMetadata(std::span<const PackageView> packages);
AppMetadata ReadAppMetadata(std::span<const std::filesystem::path> packages);

void BuildApp(const std::filesystem::path& stub, const std::filesystem::path& output,
              std::span<const std::filesystem::path> packages, const AppMetadata& metadata, ExpansionScan scan);

bool IsWinAndApp(const std::filesystem::path& exe);
void UpdateApp(const std::filesystem::path& stub, const std::filesystem::path& exe);

} // namespace winand::cli
