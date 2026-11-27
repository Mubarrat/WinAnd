#pragma once

#include <span>
#include <vector>

namespace winand::cli {

std::vector<char> InflateZipMember(std::span<const char> compressed, size_t size);

} // namespace winand::cli
