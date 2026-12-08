#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace winand::cli {

class Output;

int RunApp(const std::filesystem::path& host, std::span<const std::filesystem::path> packages,
           const std::filesystem::path& runtime_folder, const std::wstring& runtime_name,
           const std::filesystem::path& config_file,
           std::span<const std::string> args, Output& output);

} // namespace winand::cli
