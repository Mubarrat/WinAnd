#pragma once

#include "value.h"

#include <filesystem>

namespace winand {

// Loads a JSONC object and resolves its optional parent relative to the file.
std::optional<Value> load_config(const std::filesystem::path& path, std::wstring* error = nullptr);

} // namespace winand
