#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace bionic::vfs {

std::optional<std::string> proc_snapshot(std::string_view path);
std::optional<std::string> proc_executable(std::string_view path);

} // namespace bionic::vfs
