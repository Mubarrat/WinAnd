#pragma once

#include "package_file.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace winand::cli {

struct ExpansionBudget;
enum class ExpansionScan { Enabled, Disabled };

class PackageArchive {
public:
    explicit PackageArchive(std::span<const char> bytes);
    std::vector<char> Read(std::string_view name, size_t max_size) const;
    std::vector<std::string_view> Names() const;
    bool IsZip() const;
    void CheckExpansionBudget(ExpansionBudget& budget, std::string_view container = {}) const;
    using ExpandedEntry = std::function<void(std::string_view container, std::string_view name,
                                             std::span<const char> bytes)>;
    void VisitExpanded(const ExpandedEntry& visit, std::string_view container = {}) const;

private:
    struct Entry {
        size_t offset;
        size_t compressed;
        size_t size;
        unsigned method;
    };
    std::span<const char> bytes_;
    std::map<std::string_view, Entry, std::less<>> entries_;
    bool complete_ = false;
};

void CheckPackageExpansion(std::span<const std::filesystem::path> packages);
std::uint64_t AppendExpandedPackages(const std::filesystem::path& executable,
                                     std::span<const PackageView> packages, ExpansionScan scan);

} // namespace winand::cli
