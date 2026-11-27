#pragma once

#include <filesystem>
#include <string>

namespace winand::stub {

std::wstring QueryAppTitle(const std::filesystem::path& exe_path);
bool AreSameDirectory(const std::filesystem::path& a, const std::filesystem::path& b);

} // namespace winand::stub
