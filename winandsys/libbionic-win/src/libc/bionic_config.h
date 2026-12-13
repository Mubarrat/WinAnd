#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bionic {

// Honest-by-default exposure controls, published to the guest process as
// WINAND_BIONIC_* environment variables by the launcher (see
// common/bionic_config). Absent variables keep the honest defaults:
// drives mounted, /proc visible, real hostname, synthetic app ids.
struct ExposureConfig {
    bool mount_mnt_drives = true;
    // 0 = host (honest default), 1 = guest, 2 = hidden.
    int process_visibility = 0;
    uint32_t uid = 10000;
    uint32_t gid = 10000;
    std::string hostname;       // empty = real Windows computer name
    std::string uname_release;  // empty = WinAnd baseline
    bool allow_exec = false;
    bool allow_fork = false;
    bool net_loopback = true;
    bool net_lan = true;
};

// Extra file-mapping overrides in priority order (later wins on overlap is
// resolved by longest guest prefix in route_path).
struct FileMapping {
    std::string guest;
    std::wstring host;
};

// Reads the current process environment each call (cheap change beneath
// tests). Returned extras are freshly allocated per call.
ExposureConfig exposure_config();
std::vector<FileMapping> file_mappings();
// Guest environment extras (name, value) from WINAND_BIONIC_ENV_*.
std::vector<std::pair<std::string, std::string>> guest_environment_extras();

} // namespace bionic
