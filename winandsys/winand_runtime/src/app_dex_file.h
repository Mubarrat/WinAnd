#pragma once

#include <filesystem>

namespace winand::runtime {

void MarkDexSourceReadOnly(const std::filesystem::path& path);
void ClearDexSourceReadOnly(const std::filesystem::path& path) noexcept;

} // namespace winand::runtime
