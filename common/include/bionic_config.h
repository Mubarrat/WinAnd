#pragma once

#include "value.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace winand {

// Typed view of the per-app "bionic" JSONC section. Every field is optional
// in the document; nullopt means "keep the libbionic-win default".
struct BionicConfig {
    // Guest absolute path -> host directory overrides (fileMapping).
    std::map<std::wstring, std::wstring> file_mapping;
    std::optional<bool> mount_mnt_drives;
    // "self" | "all" | "hidden"
    std::optional<std::wstring> process_visibility;
    std::optional<uint32_t> uid;
    std::optional<uint32_t> gid;
    std::optional<std::wstring> hostname;
    std::optional<std::wstring> uname_release;
    std::optional<bool> allow_exec;
    std::optional<bool> allow_fork;
    std::optional<bool> network_allow_loopback;
    std::optional<bool> network_allow_lan;
    // Extra guest environment variables (name -> value).
    std::map<std::wstring, std::wstring> environment;
};

// Extracts and validates the "bionic" section. Returns nullopt (with error
// set) on type errors; an absent section yields an all-default config.
std::optional<BionicConfig> parse_bionic_config(const Value& config, std::wstring* error = nullptr);

// Flattens a BionicConfig into WINAND_BIONIC_* environment assignments that
// libbionic-win reads at load time. Values are wchar strings ready for
// SetEnvironmentVariableW. Only set fields are emitted.
std::vector<std::pair<std::wstring, std::wstring>> bionic_config_environment(const BionicConfig& config);

} // namespace winand
