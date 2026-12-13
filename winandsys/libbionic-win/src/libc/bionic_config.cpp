#include "libc/bionic_config.h"

#include <Windows.h>
#include <cstdlib>
#include <string>

namespace bionic {
namespace {

std::wstring environment_wide(const wchar_t* name) {
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (!required) return {};
    std::wstring value(required, L'\0');
    const DWORD copied = GetEnvironmentVariableW(name, value.data(), required);
    if (!copied || copied >= required) return {};
    value.resize(copied);
    return value;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
                                          static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string result(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
                        result.data(), bytes, nullptr, nullptr);
    return result;
}

bool read_bool(const wchar_t* name, bool fallback) {
    const auto value = environment_wide(name);
    if (value.empty()) return fallback;
    return value != L"0";
}

uint32_t read_uint32(const wchar_t* name, uint32_t fallback) {
    const auto value = environment_wide(name);
    if (value.empty()) return fallback;
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
    if (!end || *end != L'\0') return fallback;
    return static_cast<uint32_t>(parsed);
}

size_t read_index_count(const wchar_t* name) {
    const auto value = read_uint32(name, 0);
    return value > 256 ? 256 : value;
}

} // namespace

ExposureConfig exposure_config() {
    ExposureConfig config;
    config.mount_mnt_drives = read_bool(L"WINAND_BIONIC_MOUNT_MNT", true);
    const auto visibility = environment_wide(L"WINAND_BIONIC_PROC_VISIBILITY");
    if (visibility == L"guest") config.process_visibility = 1;
    else if (visibility == L"hidden") config.process_visibility = 2;
    else config.process_visibility = 0; // "host" or unset: honest default
    config.uid = read_uint32(L"WINAND_BIONIC_UID", 10000);
    config.gid = read_uint32(L"WINAND_BIONIC_GID", 10000);
    config.hostname = wide_to_utf8(environment_wide(L"WINAND_BIONIC_HOSTNAME"));
    config.uname_release = wide_to_utf8(environment_wide(L"WINAND_BIONIC_UNAME_RELEASE"));
    config.allow_exec = read_bool(L"WINAND_BIONIC_ALLOW_EXEC", false);
    config.allow_fork = read_bool(L"WINAND_BIONIC_ALLOW_FORK", false);
    config.net_loopback = read_bool(L"WINAND_BIONIC_NET_LOOPBACK", true);
    config.net_lan = read_bool(L"WINAND_BIONIC_NET_LAN", true);
    return config;
}

std::vector<FileMapping> file_mappings() {
    std::vector<FileMapping> mappings;
    const size_t count = read_index_count(L"WINAND_BIONIC_MAP_COUNT");
    mappings.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        const auto guest_name = L"WINAND_BIONIC_MAP_GUEST_" + std::to_wstring(index);
        const auto host_name = L"WINAND_BIONIC_MAP_HOST_" + std::to_wstring(index);
        auto guest = wide_to_utf8(environment_wide(guest_name.c_str()));
        auto host = environment_wide(host_name.c_str());
        if (!guest.empty() && !host.empty() && guest.front() == '/')
            mappings.push_back({std::move(guest), std::move(host)});
    }
    return mappings;
}

std::vector<std::pair<std::string, std::string>> guest_environment_extras() {
    std::vector<std::pair<std::string, std::string>> extras;
    const size_t count = read_index_count(L"WINAND_BIONIC_ENV_COUNT");
    extras.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        const auto name_var = L"WINAND_BIONIC_ENV_NAME_" + std::to_wstring(index);
        const auto value_var = L"WINAND_BIONIC_ENV_VALUE_" + std::to_wstring(index);
        auto name = wide_to_utf8(environment_wide(name_var.c_str()));
        auto value = wide_to_utf8(environment_wide(value_var.c_str()));
        if (!name.empty() && name.find('=') == std::string::npos)
            extras.emplace_back(std::move(name), std::move(value));
    }
    return extras;
}

} // namespace bionic
