#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace bionic::vfs {

struct Mounts {
    std::wstring sdcard;
    std::wstring data;
    std::wstring system;
    std::wstring temp;
};

Mounts load_mounts();
void apply_mount_config(Mounts& mounts, const std::wstring& config_path);

enum class PathKind { disk, proc, device, mount_directory };

struct RoutedPath {
    PathKind kind;
    std::string guest;
    std::wstring host;
};

// directory is an absolute guest path obtained from the current directory or a dirfd.
std::optional<RoutedPath> route_path(const Mounts& mounts, std::string_view directory,
                                     std::string_view path);

// Translate a resolved host path back into the guest mount namespace when it
// remains inside the same mount that owned the original guest path.
std::optional<std::string> canonical_guest_path(const Mounts& mounts,
                                                std::string_view original_guest_path,
                                                std::wstring_view final_host_path);

} // namespace bionic::vfs
