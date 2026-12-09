#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace winand::runtime {

namespace detail {

inline bool IsWithin(const std::filesystem::path& candidate,
                     const std::filesystem::path& root) {
    const auto relative = candidate.lexically_relative(root);
    if (relative.empty()) return candidate == root;
    if (relative.is_absolute()) return false;
    const auto first = *relative.begin();
    return first != L".." && first != L".";
}

inline bool HasSafeGuestComponents(std::string_view path) {
    if (path.empty() || path.front() != '/' || path.find('\\') != path.npos ||
        path.find('\0') != path.npos)
        return false;
    size_t begin = 1;
    while (begin < path.size()) {
        const size_t end = path.find('/', begin);
        const auto component = path.substr(begin, end == path.npos ? path.size() - begin : end - begin);
        if (component.empty() || component == "." || component == "..") return false;
        if (end == path.npos) break;
        begin = end + 1;
    }
    return true;
}

inline std::optional<std::filesystem::path> GuestAbsolutePath(
    std::string_view guest_path,
    const std::filesystem::path& data_root,
    const std::filesystem::path& system_root) {
    if (!HasSafeGuestComponents(guest_path)) return std::nullopt;
    if (guest_path.starts_with("/data/") && !data_root.empty()) {
        return (data_root / std::filesystem::path(guest_path.substr(6))).lexically_normal();
    }
    if (guest_path.starts_with("/system/") && !system_root.empty()) {
        return (system_root / std::filesystem::path(guest_path.substr(8))).lexically_normal();
    }
    if (guest_path.starts_with("/apex/") && !system_root.empty()) {
        return (system_root / L"apex" / std::filesystem::path(guest_path.substr(6))).lexically_normal();
    }
    if (guest_path.starts_with("/mnt/") && guest_path.size() > 7 &&
        std::isalpha(static_cast<unsigned char>(guest_path[5])) && guest_path[6] == '/') {
        std::filesystem::path host;
        host += static_cast<char>(guest_path[5]);
        host += ":/";
        host += std::filesystem::path(guest_path.substr(7));
        return host.lexically_normal();
    }
    return std::nullopt;
}

}  // namespace detail

// Resolve only an ART OAT ELF path. The file must be inside WinAnd's data root
// or one of the active extracted-app roots. weakly_canonical() checks existing
// path components so a reparse point cannot escape the configured roots.
inline std::optional<std::filesystem::path> ResolveGuestOatPath(
    std::string_view guest_path,
    const std::filesystem::path& data_root,
    const std::filesystem::path& system_root,
    const std::vector<std::filesystem::path>& app_roots) {
    if (!guest_path.ends_with(".odex")) return std::nullopt;
    const auto host_path = detail::GuestAbsolutePath(guest_path, data_root, system_root);
    if (!host_path) return std::nullopt;

    std::error_code error;
    const auto candidate = std::filesystem::weakly_canonical(*host_path, error);
    if (error || !std::filesystem::is_regular_file(candidate, error) || error)
        return std::nullopt;

    std::vector<std::filesystem::path> roots;
    roots.reserve(app_roots.size() + 1);
    if (!data_root.empty()) roots.push_back(data_root);
    if (!system_root.empty()) roots.push_back(system_root);
    roots.insert(roots.end(), app_roots.begin(), app_roots.end());
    for (const auto& root : roots) {
        error.clear();
        const auto canonical_root = std::filesystem::weakly_canonical(root, error);
        if (!error && detail::IsWithin(candidate, canonical_root)) return candidate;
    }
    return std::nullopt;
}

}  // namespace winand::runtime
