#pragma once

#include "value.h"

#include <filesystem>
#include <optional>
#include <string_view>

namespace winand {

std::wstring default_app_config_text();

// Resolves the app's manual JSONC config and its parent chain.
std::optional<Value> load_app_config(const std::filesystem::path& executable,
                                     const std::filesystem::path& working_directory = {},
                                     std::wstring* error = nullptr,
                                     const std::filesystem::path& explicit_config = {});

// Updates a string setting in an app's manual JSONC file without reformatting
// unrelated text, comments, or structure.
bool save_app_config_string(const std::filesystem::path& config_file,
                            Value::PathSpan path,
                            std::wstring_view value,
                            std::wstring* error = nullptr);

inline bool save_app_config_string(const std::filesystem::path& config_file,
                                   Value::PathInit path,
                                   std::wstring_view value,
                                   std::wstring* error = nullptr) {
    return save_app_config_string(config_file, Value::PathSpan(path.begin(), path.size()),
                                  value, error);
}

} // namespace winand
