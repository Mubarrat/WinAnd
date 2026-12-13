#include "bionic_config.h"

#include "encoding.h"

#include <cmath>

namespace winand {
namespace {

bool fail(std::wstring* error, const wchar_t* message) {
    if (error) *error = message;
    return false;
}

// Returns true when a value was stored; false with error set on type error;
// false without error when the key is absent.
bool read_bool(const Value& root, Value::PathInit path, bool& out, std::wstring* error, const wchar_t* label) {
    if (const auto value = root.boolean(path)) { out = *value; return true; }
    if (root.lookup(path)) { fail(error, label); return false; }
    return false;
}

bool has_error(const std::wstring* error) { return error && !error->empty(); }

} // namespace

std::optional<BionicConfig> parse_bionic_config(const Value& config, std::wstring* error) {
    if (error) error->clear();
    BionicConfig result;
    const auto* section = config.lookup({L"bionic"});
    if (!section) return result;
    const auto* object = std::get_if<Value::Object>(&section->data);
    if (!object) {
        fail(error, L"bionic config section must be an object");
        return std::nullopt;
    }

    const auto& root = *section;

    // fileMapping: guest path -> host directory (strings only).
    if (const auto* mapping = root.lookup({L"fileMapping"})) {
        const auto* map_object = std::get_if<Value::Object>(&mapping->data);
        if (!map_object) {
            fail(error, L"bionic.fileMapping must be an object of guest-path to host-directory strings");
            return std::nullopt;
        }
        for (const auto& [guest, host] : *map_object) {
            const auto* host_text = std::get_if<std::wstring>(&host.data);
            if (!host_text || guest.empty() || guest.front() != L'/') {
                fail(error, L"bionic.fileMapping keys must be absolute guest paths with string values");
                return std::nullopt;
            }
            result.file_mapping[guest] = *host_text;
        }
    }

    {
        bool flag = false;
        if (read_bool(root, {L"mountMntDrives"}, flag, error, L"bionic.mountMntDrives must be a boolean"))
            result.mount_mnt_drives = flag;
        else if (has_error(error)) return std::nullopt;
    }

    if (const auto visibility = root.string({L"processVisibility"})) {
        if (*visibility != L"guest" && *visibility != L"host" && *visibility != L"hidden") {
            fail(error, L"bionic.processVisibility must be host, guest, or hidden");
            return std::nullopt;
        }
        result.process_visibility = visibility;
    } else if (root.lookup({L"processVisibility"})) {
        fail(error, L"bionic.processVisibility must be a string");
        return std::nullopt;
    }

    if (const auto uid = root.number({L"uid"})) {
        if (*uid < 0 || *uid > 4294967295.0 || std::floor(*uid) != *uid) {
            fail(error, L"bionic.uid must be an unsigned 32-bit integer");
            return std::nullopt;
        }
        result.uid = static_cast<uint32_t>(*uid);
    } else if (root.lookup({L"uid"})) {
        fail(error, L"bionic.uid must be a number");
        return std::nullopt;
    }
    if (const auto gid = root.number({L"gid"})) {
        if (*gid < 0 || *gid > 4294967295.0 || std::floor(*gid) != *gid) {
            fail(error, L"bionic.gid must be an unsigned 32-bit integer");
            return std::nullopt;
        }
        result.gid = static_cast<uint32_t>(*gid);
    } else if (root.lookup({L"gid"})) {
        fail(error, L"bionic.gid must be a number");
        return std::nullopt;
    }

    if (auto value = root.string({L"hostname"})) result.hostname = value;
    else if (root.lookup({L"hostname"})) {
        fail(error, L"bionic.hostname must be a string");
        return std::nullopt;
    }
    if (auto value = root.string({L"unameRelease"})) result.uname_release = value;
    else if (root.lookup({L"unameRelease"})) {
        fail(error, L"bionic.unameRelease must be a string");
        return std::nullopt;
    }

    {
        bool flag = false;
        if (read_bool(root, {L"allowExec"}, flag, error, L"bionic.allowExec must be a boolean"))
            result.allow_exec = flag;
        else if (has_error(error)) return std::nullopt;
    }
    {
        bool flag = false;
        if (read_bool(root, {L"allowFork"}, flag, error, L"bionic.allowFork must be a boolean"))
            result.allow_fork = flag;
        else if (has_error(error)) return std::nullopt;
    }

    if (const auto* network = root.lookup({L"network"})) {
        const auto* net_object = std::get_if<Value::Object>(&network->data);
        if (!net_object) {
            fail(error, L"bionic.network must be an object");
            return std::nullopt;
        }
        {
            bool flag = false;
            if (read_bool(root, {L"network", L"allowLoopback"}, flag, error,
                          L"bionic.network.allowLoopback must be a boolean"))
                result.network_allow_loopback = flag;
            else if (has_error(error)) return std::nullopt;
        }
        {
            bool flag = false;
            if (read_bool(root, {L"network", L"allowLan"}, flag, error,
                          L"bionic.network.allowLan must be a boolean"))
                result.network_allow_lan = flag;
            else if (has_error(error)) return std::nullopt;
        }
    }

    if (const auto* env = root.lookup({L"environment"})) {
        const auto* env_object = std::get_if<Value::Object>(&env->data);
        if (!env_object) {
            fail(error, L"bionic.environment must be an object of name to value strings");
            return std::nullopt;
        }
        for (const auto& [name, value] : *env_object) {
            const auto* text = std::get_if<std::wstring>(&value.data);
            if (!text || name.empty() || name.find(L'=') != std::wstring::npos) {
                fail(error, L"bionic.environment keys must be valid names with string values");
                return std::nullopt;
            }
            result.environment[name] = *text;
        }
    }

    return result;
}

std::vector<std::pair<std::wstring, std::wstring>> bionic_config_environment(const BionicConfig& config) {
    std::vector<std::pair<std::wstring, std::wstring>> assignments;
    auto boolean_text = [](bool value) { return std::wstring(value ? L"1" : L"0"); };
    if (config.mount_mnt_drives)
        assignments.emplace_back(L"WINAND_BIONIC_MOUNT_MNT", boolean_text(*config.mount_mnt_drives));
    if (config.process_visibility)
        assignments.emplace_back(L"WINAND_BIONIC_PROC_VISIBILITY", *config.process_visibility);
    if (config.uid)
        assignments.emplace_back(L"WINAND_BIONIC_UID", std::to_wstring(*config.uid));
    if (config.gid)
        assignments.emplace_back(L"WINAND_BIONIC_GID", std::to_wstring(*config.gid));
    if (config.hostname)
        assignments.emplace_back(L"WINAND_BIONIC_HOSTNAME", *config.hostname);
    if (config.uname_release)
        assignments.emplace_back(L"WINAND_BIONIC_UNAME_RELEASE", *config.uname_release);
    if (config.allow_exec)
        assignments.emplace_back(L"WINAND_BIONIC_ALLOW_EXEC", boolean_text(*config.allow_exec));
    if (config.allow_fork)
        assignments.emplace_back(L"WINAND_BIONIC_ALLOW_FORK", boolean_text(*config.allow_fork));
    if (config.network_allow_loopback)
        assignments.emplace_back(L"WINAND_BIONIC_NET_LOOPBACK", boolean_text(*config.network_allow_loopback));
    if (config.network_allow_lan)
        assignments.emplace_back(L"WINAND_BIONIC_NET_LAN", boolean_text(*config.network_allow_lan));
    // Mapping and guest env travel as indexed pairs to keep one var per entry.
    size_t index = 0;
    for (const auto& [guest, host] : config.file_mapping) {
        assignments.emplace_back(L"WINAND_BIONIC_MAP_GUEST_" + std::to_wstring(index), guest);
        assignments.emplace_back(L"WINAND_BIONIC_MAP_HOST_" + std::to_wstring(index), host);
        ++index;
    }
    assignments.emplace_back(L"WINAND_BIONIC_MAP_COUNT", std::to_wstring(index));
    index = 0;
    for (const auto& [name, value] : config.environment) {
        assignments.emplace_back(L"WINAND_BIONIC_ENV_NAME_" + std::to_wstring(index), name);
        assignments.emplace_back(L"WINAND_BIONIC_ENV_VALUE_" + std::to_wstring(index), value);
        ++index;
    }
    assignments.emplace_back(L"WINAND_BIONIC_ENV_COUNT", std::to_wstring(index));
    return assignments;
}

} // namespace winand
