#pragma once

#include "libc/vfs/path.h"
#include "devtools_vfs_snapshot.h"
#include "encoding.h"

#include <map>

namespace bionic::vfs {

// Guest mount state is published by the owner, never reconstructed from the
// inspector's environment. This path is opt-in and never changes guest I/O.
inline void publish_mount_snapshot(const Mounts& mounts,
    const std::map<std::string, std::wstring, std::less<>>& binds) noexcept {
    wchar_t enabled[2]{};
    if (::GetEnvironmentVariableW(L"WINAND_DEVTOOLS_INSPECT", enabled, 2) != 1 || enabled[0] != L'1') return;
    try {
        using namespace winand::devtools_telemetry;
        static VfsPublisher publisher;
        auto snapshot = std::make_unique<VfsPayload>();
        snapshot->version = vfs_version;
        AppendMount(*snapshot, L"/sdcard", mounts.sdcard);
        AppendMount(*snapshot, L"/storage/emulated/0", mounts.sdcard);
        AppendMount(*snapshot, L"/data/data", mounts.data);
        AppendMount(*snapshot, L"/data/user/0", mounts.data);
        AppendMount(*snapshot, L"/system", mounts.system);
        AppendMount(*snapshot, L"/apex", mounts.system.empty() ? L"" : mounts.system + L"\\apex");
        AppendMount(*snapshot, L"/tmp", mounts.temp);
        AppendMount(*snapshot, L"/data/local/tmp", mounts.temp);
        AppendMount(*snapshot, L"/proc", L"");
        AppendMount(*snapshot, L"/dev", L"");
        for (const auto& [guest, host] : binds) AppendMount(*snapshot, winand::utf16(guest), host);
        publisher.Publish(*snapshot);
    } catch (...) {} // Failure is deliberately nonfatal.
}

} // namespace bionic::vfs
