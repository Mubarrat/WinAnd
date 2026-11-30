#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <optional>
#include <vector>

namespace winand::devtools {

std::wstring ReadLaunchLog(const std::filesystem::path& path);

struct LaunchEvent {
    std::size_t line;
    std::wstring message;
    std::wstring_view stage;
    bool failure;
};

struct LaunchCapture {
    std::vector<LaunchEvent> events;
    std::optional<std::size_t> first_failure;
};

LaunchCapture AnalyzeLaunchLog(std::wstring_view text);

} // namespace winand::devtools
