#pragma once

#include <filesystem>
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

struct ExpandedPackageView {
    size_t package_index;
    std::string_view container;
    std::string_view name;
    std::span<const char> bytes;
};

// Views borrow the executable buffer. Older packages may have no expanded section.
std::vector<ExpandedPackageView> expanded_packages(std::span<const char> executable);

// Overlay V1 uses little-endian integers. Each entry is name length (u32),
// payload length (u64), UTF-8 basename, then unchanged payload bytes.
// The footer is "WINANDPK" followed by version (u32), entry count (u32)
// and the absolute start of the first entry (u64). Existing versions are immutable.
bool has_pe_certificate(std::span<const char> executable);
std::vector<PackageView> embedded_packages(std::span<const char> executable);
void append_package_views(const std::filesystem::path& executable, std::span<const PackageView> files);
void append_packages(const std::filesystem::path& executable, std::span<const std::filesystem::path> files);

} // namespace winand
