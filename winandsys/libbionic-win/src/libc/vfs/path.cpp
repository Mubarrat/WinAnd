#include "libc/vfs/path.h"
#include "libc/bionic_config.h"
#include "config.h"

#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <limits>

namespace bionic::vfs {
namespace {

bool is_at_or_below(std::string_view path, std::string_view mount) {
    return path == mount || (path.starts_with(mount) && path[mount.size()] == '/');
}

bool drive_letter(char letter) {
    return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z');
}

bool append_components(std::string& result, std::string_view input) {
    while (!input.empty()) {
        const auto slash = input.find('/');
        const auto component = input.substr(0, slash);
        input = slash == input.npos ? std::string_view{} : input.substr(slash + 1);
        if (component.empty() || component == ".") continue;
        if (component == "..") {
            if (!result.empty()) result.resize(result.rfind('/'));
            continue;
        }
        if (component.find_first_of(R"(\:*?"<>|)") != component.npos ||
            std::any_of(component.begin(), component.end(), [](unsigned char c) {
                return c < 32;
            })) return false;
        result.push_back('/');
        result.append(component);
    }
    return true;
}

std::optional<std::wstring> to_utf16(std::string_view input) {
    if (input.empty()) return std::wstring{};
    if (input.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return std::nullopt;
    }
    const int size = static_cast<int>(input.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), size,
                                           nullptr, 0);
    if (length == 0) return std::nullopt;
    std::wstring output(length, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), size, output.data(),
                            length) == 0) return std::nullopt;
    return output;
}

std::optional<std::wstring> extended_host_path(std::wstring root, std::string_view suffix) {
    std::replace(root.begin(), root.end(), L'/', L'\\');
    const auto tail = to_utf16(suffix);
    if (root.empty() || !tail) return std::nullopt;

    if (root.starts_with(LR"(\\?\)")) {
        // An already extended path is absolute and is passed through as configured.
    } else if (root.starts_with(LR"(\\)") && !root.starts_with(LR"(\\.\)")) {
        root = LR"(\\?\UNC\)" + root.substr(2);
    } else if (root.size() >= 3 && root[1] == L':' && root[2] == L'\\' &&
               ((root[0] >= L'A' && root[0] <= L'Z') || (root[0] >= L'a' && root[0] <= L'z'))) {
        root.insert(0, LR"(\\?\)");
    } else {
        return std::nullopt;
    }

    if (!tail->empty()) {
        if (root.back() == L'\\') root.pop_back();
        const size_t suffix_start = root.size();
        root.append(*tail);
        std::replace(root.begin() + suffix_start, root.end(), L'/', L'\\');
    }
    return root;
}

std::wstring environment(const wchar_t* name) {
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (!required) return {};
    std::wstring value(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), required);
    if (!length || length >= required) return {};
    value.resize(length);
    return value;
}

std::wstring default_root(const wchar_t* base, const wchar_t* suffix) {
    auto root = environment(base);
    if (!root.empty()) root.append(suffix);
    return root;
}

std::wstring installed_system_root() {
    auto configured = default_root(L"WINAND_SYS_INSTALL_DIR", LR"(\system)");
    if (!configured.empty()) return configured;

    const HMODULE bionic = GetModuleHandleW(L"libbionic-win.dll");
    if (!bionic) return {};
    wchar_t filename[32768];
    const DWORD length = GetModuleFileNameW(bionic, filename, 32768);
    if (!length || length >= 32768) return {};
    const auto bin = std::filesystem::path(std::wstring_view(filename, length)).parent_path();
    return (bin.parent_path() / L"system").wstring();
}

struct MountSetting {
    const wchar_t* key;
    const wchar_t* environment_name;
    std::wstring Mounts::*field;
};

constexpr MountSetting settings[] = {
    {L"sdcard", L"WINAND_SDCARD", &Mounts::sdcard},
    {L"data", L"WINAND_DATA", &Mounts::data},
    {L"system", L"WINAND_SYSTEM", &Mounts::system},
    {L"temp", L"WINAND_TEMP", &Mounts::temp},
};

std::wstring expand_root(const std::wstring& value) {
    const DWORD required = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
    if (!required || required > 32768) return {};
    std::wstring expanded(required, L'\0');
    const DWORD length = ExpandEnvironmentStringsW(value.c_str(), expanded.data(), required);
    if (!length || length > required) return {};
    expanded.resize(length - 1);
    if (!extended_host_path(expanded, {})) return {};
    return expanded;
}

} // namespace

void apply_mount_config(Mounts& mounts, const std::wstring& config_path) {
    if (config_path.empty()) return;
    const auto config = winand::load_config(config_path);
    if (!config) return;
    for (const auto& setting : settings) {
        const auto value = config->string({L"vfs", setting.key});
        if (!value || value->find(L'\0') != value->npos) continue;
        auto root = expand_root(*value);
        if (!root.empty()) mounts.*setting.field = std::move(root);
    }
}

Mounts load_mounts() {
    Mounts mounts{
        default_root(L"USERPROFILE", LR"(\WinAnd\sdcard)"),
        default_root(L"LOCALAPPDATA", LR"(\WinAnd\data)"),
        installed_system_root(),
        default_root(L"TEMP", LR"(\WinAnd)"),
    };
    auto config = environment(L"WINAND_VFS_CONFIG");
    if (config.empty()) {
        wchar_t executable[32768];
        const DWORD length = GetModuleFileNameW(nullptr, executable, 32768);
        if (length && length < 32768) {
            config.assign(executable, length);
            config.append(L".config");
        }
    }
    apply_mount_config(mounts, config);
    for (const auto& setting : settings) {
        const auto value = environment(setting.environment_name);
        if (value.empty()) continue;
        auto root = expand_root(value);
        if (!root.empty()) mounts.*setting.field = std::move(root);
    }
    return mounts;
}

std::optional<RoutedPath> route_path(const Mounts& mounts, std::string_view directory,
                                     std::string_view path) {
    if (path.empty()) return std::nullopt;

    std::string guest;
    if (path.front() != '/' &&
        (!directory.starts_with('/') || !append_components(guest, directory))) {
        return std::nullopt;
    }
    if (!append_components(guest, path)) return std::nullopt;
    if (guest.empty()) guest = "/";
    if (guest == "/" || guest == "/mnt" || guest == "/storage" || guest == "/storage/emulated" ||
        guest == "/data" || guest == "/data/user" || guest == "/data/local") {
        return RoutedPath{PathKind::mount_directory, std::move(guest), {}};
    }
    if (is_at_or_below(guest, "/proc")) return RoutedPath{PathKind::proc, std::move(guest), {}};
    if (is_at_or_below(guest, "/dev")) return RoutedPath{PathKind::device, std::move(guest), {}};

    struct Mount {
        std::string_view guest;
        const std::wstring& host;
    };
    const std::wstring apex = mounts.system.empty() ? L"" : mounts.system + LR"(\apex)";
    const Mount mappings[] = {
        {"/sdcard", mounts.sdcard}, {"/storage/emulated/0", mounts.sdcard},
        {"/data/data", mounts.data}, {"/data/user/0", mounts.data},
        {"/system", mounts.system}, {"/apex", apex},
        {"/tmp", mounts.temp}, {"/data/local/tmp", mounts.temp},
        {"/data", mounts.data},
    };
    std::optional<std::wstring> host;
    const auto exposure = bionic::exposure_config();
    // Per-app fileMapping overrides win over built-in mounts (longest prefix).
    {
        const auto extras = bionic::file_mappings();
        const bionic::FileMapping* best = nullptr;
        for (const auto& mapping : extras) {
            if (!is_at_or_below(guest, mapping.guest)) continue;
            if (!best || mapping.guest.size() > best->guest.size()) best = &mapping;
        }
        if (best) {
            auto expanded = expand_root(best->host);
            if (!expanded.empty())
                host = extended_host_path(expanded, std::string_view(guest).substr(best->guest.size()));
        }
    }
    if (host) {
        return RoutedPath{PathKind::disk, std::move(guest), std::move(*host)};
    }
    // Android init normally publishes these copies from /system/etc/aconfig.
    if (guest == "/metadata/aconfig/maps/system.package.map") {
        host = extended_host_path(mounts.system, "/etc/aconfig/package.map");
    } else if (guest == "/metadata/aconfig/maps/system.flag.map") {
        host = extended_host_path(mounts.system, "/etc/aconfig/flag.map");
    } else if (guest == "/metadata/aconfig/boot/system.val") {
        host = extended_host_path(mounts.system, "/etc/aconfig/flag.val");
    } else if (!exposure.mount_mnt_drives && is_at_or_below(guest, "/mnt")) {
        return std::nullopt;
    } else if (guest.starts_with("/mnt/") && guest.size() >= 6 && drive_letter(guest[5]) &&
        (guest.size() == 6 || guest[6] == '/')) {
        const char drive = guest[5] >= 'a' ? guest[5] - 'a' + 'A' : guest[5];
        host = extended_host_path(std::wstring(1, static_cast<wchar_t>(drive)) + LR"(:\)",
                                  std::string_view(guest).substr(6));
    } else {
        for (const auto& mount : mappings) {
            if (!is_at_or_below(guest, mount.guest)) continue;
            host = extended_host_path(mount.host, std::string_view(guest).substr(mount.guest.size()));
            break;
        }
    }
    if (!host) return std::nullopt;
    return RoutedPath{PathKind::disk, std::move(guest), std::move(*host)};
}

std::optional<std::string> canonical_guest_path(const Mounts& mounts,
                                                std::string_view original_guest_path,
                                                std::wstring_view final_host_path) {
    struct GuestMount {
        std::string_view guest;
        std::wstring host;
    };
    const GuestMount mappings[] = {
        {"/data/user/0", mounts.data},
        {"/data/data", mounts.data},
        {"/storage/emulated/0", mounts.sdcard},
        {"/sdcard", mounts.sdcard},
        {"/apex", mounts.system.empty() ? L"" : mounts.system + LR"(\apex)"},
        {"/system", mounts.system},
        {"/data/local/tmp", mounts.temp},
        {"/tmp", mounts.temp},
    };

    const GuestMount* selected = nullptr;
    for (const auto& mapping : mappings) {
        if (mapping.host.empty() || !is_at_or_below(original_guest_path, mapping.guest)) continue;
        if (!selected || mapping.guest.size() > selected->guest.size()) selected = &mapping;
    }
    if (!selected) return std::nullopt;

    const auto root_path = extended_host_path(selected->host, {});
    if (!root_path) return std::nullopt;
    HANDLE root = CreateFileW(root_path->c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_POSIX_SEMANTICS, nullptr);
    if (root == INVALID_HANDLE_VALUE) return std::nullopt;

    const DWORD required = GetFinalPathNameByHandleW(root, nullptr, 0, 0);
    if (!required) {
        CloseHandle(root);
        return std::nullopt;
    }
    std::wstring canonical_root(required, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(root, canonical_root.data(), required, 0);
    CloseHandle(root);
    if (!length || length >= required) return std::nullopt;
    canonical_root.resize(length);
    while (canonical_root.size() > 7 && canonical_root.back() == L'\\')
        canonical_root.pop_back();
    const bool root_has_separator = canonical_root.back() == L'\\';

    if (final_host_path.size() < canonical_root.size() ||
        CompareStringOrdinal(canonical_root.data(), static_cast<int>(canonical_root.size()),
                             final_host_path.data(), static_cast<int>(canonical_root.size()),
                             TRUE) != CSTR_EQUAL ||
        (!root_has_separator && final_host_path.size() > canonical_root.size() &&
         final_host_path[canonical_root.size()] != L'\\')) return std::nullopt;

    std::wstring_view suffix = final_host_path.substr(canonical_root.size());
    if (suffix.empty()) return std::string(selected->guest);
    std::wstring separated_suffix;
    if (root_has_separator && suffix.front() != L'\\') {
        separated_suffix.reserve(suffix.size() + 1);
        separated_suffix.push_back(L'\\');
        separated_suffix.append(suffix);
        suffix = separated_suffix;
    }
    const int byte_count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        suffix.data(), static_cast<int>(suffix.size()), nullptr, 0, nullptr, nullptr);
    if (!byte_count) return std::nullopt;
    std::string guest_suffix(static_cast<size_t>(byte_count), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, suffix.data(),
            static_cast<int>(suffix.size()), guest_suffix.data(), byte_count, nullptr, nullptr))
        return std::nullopt;
    std::ranges::replace(guest_suffix, '\\', '/');
    return std::string(selected->guest) + guest_suffix;
}

} // namespace bionic::vfs
