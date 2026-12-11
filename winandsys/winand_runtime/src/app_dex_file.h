#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace winand::runtime {

void MarkDexSourceReadOnly(const std::filesystem::path& path);
void ClearDexSourceReadOnly(const std::filesystem::path& path) noexcept;

struct AppDexSources {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
    std::vector<std::string> sha256;
};

// Publishes immutable, stable APK paths under the WinAnd data root. The
// source-set key changes when any base or split APK bytes change.
AppDexSources PrepareAppDexSources(
    const std::filesystem::path& data_root, std::wstring_view package_id,
    const std::vector<std::span<const char>>& apk_bytes);

} // namespace winand::runtime
