#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::runtime {

struct AppOatCacheIdentity {
    std::vector<std::string> apk_sha256;
    std::string system_sha256;
    std::string boot_image_sha256;
    std::string runtime_sha256;
    std::string compiler_sha256;
    std::wstring compiler_options;
    std::uint32_t translator_version = 1;
};

struct AppOatCacheFiles {
    std::filesystem::path directory;
    std::filesystem::path odex;
    std::filesystem::path vdex;
    std::filesystem::path tls_plan;
    std::optional<std::filesystem::path> translated_odex;
    std::optional<std::filesystem::path> syscall_plan;
};

std::string ComputeAppOatCacheKey(const AppOatCacheIdentity& identity);
std::string Sha256FileHex(const std::filesystem::path& path);

// The source directory must contain app.odex, app.vdex, and
// app.odex.winand-tls.bin. The syscall image and plan are optional as a pair.
// A complete generation is copied, hashed, manifested, then atomically renamed
// to an immutable, unique directory under root/key.
AppOatCacheFiles PublishAppOatCacheGeneration(
    const std::filesystem::path& root, const std::string& key,
    const AppOatCacheIdentity& identity,
    const std::filesystem::path& generated_directory);

// Returns the first complete generation whose identity and every artifact
// digest validate. Invalid or interrupted generations are ignored.
std::optional<AppOatCacheFiles> ValidateAppOatCacheGeneration(
    const std::filesystem::path& root, const std::string& key,
    const AppOatCacheIdentity& identity);

} // namespace winand::runtime
