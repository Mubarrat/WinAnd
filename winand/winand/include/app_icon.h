#pragma once

#include "package_archive.h"

#include <cstdint>
#include <map>
#include <string>

namespace winand::cli {

std::vector<char> FindPackageIcon(const PackageArchive& archive, std::wstring_view reference,
    bool bundle, const std::map<std::uint32_t, std::wstring>& resources, bool use_default_names);

} // namespace winand::cli
