#pragma once

#include <filesystem>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace winand {

class PackageFile {
public:
    explicit PackageFile(const std::filesystem::path& path, bool prefer_memory = false);
    ~PackageFile();
    PackageFile(const PackageFile&) = delete;
    PackageFile& operator=(const PackageFile&) = delete;

    std::span<const char> bytes() const;

private:
    std::vector<char> memory_;
    std::span<const char> view_;
};

struct PackageView {
    std::wstring name;
    std::span<const char> bytes;
};

struct AppBundleView {
    std::uint64_t offset;
    std::uint64_t size;
};

struct ExpandedPackageView {
    size_t package_index;
    std::string_view container;
    std::string_view name;
    std::span<const char> bytes;
};

// Views borrow the executable buffer. Older packages may have no expanded section.
std::vector<ExpandedPackageView> expanded_packages(std::span<const char> executable);
std::optional<AppBundleView> app_bundle(std::span<const char> executable);
std::uint32_t package_overlay_version(std::span<const char> executable) noexcept;

// Package overlays use little-endian integers. Each entry is name length
// (u32), payload length (u64), UTF-8 basename, then unchanged payload bytes.
// WPK v1 stores the record offset; v2 adds the optional absolute WINANDAB
// offset so readers can locate app bundles without scanning the executable.
bool has_pe_certificate(std::span<const char> executable);
std::vector<PackageView> embedded_packages(std::span<const char> executable);
void append_package_views(const std::filesystem::path& executable, std::span<const PackageView> files,
                          std::uint64_t app_bundle_offset = 0);
void append_packages(const std::filesystem::path& executable, std::span<const std::filesystem::path> files);

} // namespace winand
