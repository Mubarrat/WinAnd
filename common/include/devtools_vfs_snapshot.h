#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <optional>
#include <memory>
#include <iterator>
#include <cwchar>

namespace winand::devtools_telemetry {

// Fixed-width, versioned, bounded cross-process ABI. Only read-only handles
// are opened by inspectors. Two buffers preserve the last complete snapshot
// if the debugger stops the publisher during an update.
constexpr uint32_t vfs_version = 1;
constexpr size_t vfs_mount_limit = 64;
struct VfsMount { wchar_t guest[512]; wchar_t host[2048]; };
struct VfsPayload { uint32_t version, count, dropped; VfsMount mounts[vfs_mount_limit]; };
struct VfsShared { alignas(4) volatile LONG generation; VfsPayload slots[2]; };
static_assert(sizeof(wchar_t) == 2);

inline std::wstring MappingName(HANDLE process, DWORD pid) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!::GetProcessTimes(process, &creation, &exit, &kernel, &user)) return {};
    const uint64_t stamp = (uint64_t(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
    return L"Local\\WinAnd.DevTools.Vfs.v1." + std::to_wstring(pid) + L"." + std::to_wstring(stamp);
}
inline void AppendMount(VfsPayload& data, std::wstring_view guest, std::wstring_view host) noexcept {
    if (data.count >= vfs_mount_limit || guest.empty() || guest.size() >= std::size(VfsMount{}.guest) ||
        host.size() >= std::size(VfsMount{}.host) || guest.find(L'\0') != guest.npos || host.find(L'\0') != host.npos) {
        ++data.dropped; return;
    }
    auto& row = data.mounts[data.count++];
    std::memset(&row, 0, sizeof(row));
    std::memcpy(row.guest, guest.data(), guest.size() * sizeof(wchar_t));
    if (!host.empty()) std::memcpy(row.host, host.data(), host.size() * sizeof(wchar_t));
}

class VfsPublisher {
public:
    VfsPublisher() noexcept {
        try {
            const auto name = MappingName(::GetCurrentProcess(), ::GetCurrentProcessId());
            if (name.empty()) return;
            mapping_ = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(VfsShared), name.c_str());
            if (!mapping_) return;
            if (::GetLastError() == ERROR_ALREADY_EXISTS) { ::CloseHandle(mapping_); mapping_ = nullptr; return; }
            shared_ = static_cast<VfsShared*>(::MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(VfsShared)));
        } catch (...) {} // Introspection must never break guest I/O.
    }
    ~VfsPublisher() { if (shared_) ::UnmapViewOfFile(shared_); if (mapping_) ::CloseHandle(mapping_); }
    VfsPublisher(const VfsPublisher&) = delete;
    VfsPublisher& operator=(const VfsPublisher&) = delete;
    // Caller serializes writes with its existing mount-table lock.
    void Publish(const VfsPayload& data) noexcept {
        if (!shared_) return;
        const auto next = static_cast<uint32_t>(shared_->generation) + 1u;
        std::memcpy(&shared_->slots[next & 1u], &data, sizeof(data));
        MemoryBarrier();
        ::InterlockedExchange(&shared_->generation, static_cast<LONG>(next));
    }
private:
    HANDLE mapping_ = nullptr;
    VfsShared* shared_ = nullptr;
};

inline std::unique_ptr<VfsPayload> ReadVfsSnapshot(HANDLE process, DWORD pid) {
    const auto name = MappingName(process, pid);
    if (name.empty()) return {};
    struct Mapping {
        HANDLE handle = nullptr; const VfsShared* shared = nullptr;
        ~Mapping() { if (shared) ::UnmapViewOfFile(shared); if (handle) ::CloseHandle(handle); }
    } map;
    map.handle = ::OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (!map.handle) return {};
    map.shared = static_cast<const VfsShared*>(::MapViewOfFile(map.handle, FILE_MAP_READ, 0, 0, sizeof(VfsShared)));
    if (!map.shared) return {};
    auto data = std::make_unique<VfsPayload>();
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto generation = map.shared->generation;
        if (!generation) continue;
        MemoryBarrier();
        std::memcpy(data.get(), &map.shared->slots[static_cast<uint32_t>(generation) & 1u], sizeof(VfsPayload));
        MemoryBarrier();
        if (generation != map.shared->generation) continue;
        if (data->version != vfs_version || data->count > vfs_mount_limit) return {};
        for (uint32_t i = 0; i < data->count; ++i) {
            if (!std::wmemchr(data->mounts[i].guest, L'\0', std::size(data->mounts[i].guest)) ||
                !std::wmemchr(data->mounts[i].host, L'\0', std::size(data->mounts[i].host))) return {};
        }
        return data;
    }
    return {};
}

} // namespace winand::devtools_telemetry
