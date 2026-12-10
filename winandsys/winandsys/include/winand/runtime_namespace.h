#pragma once

#include "winand/desktop_transport.hpp"

#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace winand::ipc {

struct RuntimeIdentity {
    std::wstring canonical_path;
    std::wstring alias_prefix;
};

RuntimeIdentity ResolveRuntimeIdentity(const std::filesystem::path& runtime_directory);

class PrivateNamespace {
public:
    PrivateNamespace() = default;
    ~PrivateNamespace();

    PrivateNamespace(const PrivateNamespace&) = delete;
    PrivateNamespace& operator=(const PrivateNamespace&) = delete;
    PrivateNamespace(PrivateNamespace&& other) noexcept;
    PrivateNamespace& operator=(PrivateNamespace&& other) noexcept;

    static PrivateNamespace OpenOrCreate(const RuntimeIdentity& identity);

    HANDLE native_handle() const noexcept { return handle_; }
    const std::wstring& alias_prefix() const noexcept { return alias_prefix_; }

private:
    PrivateNamespace(HANDLE handle, std::wstring alias_prefix) noexcept;
    void Close() noexcept;

    HANDLE handle_{};
    std::wstring alias_prefix_;
};

class RuntimeInfo {
public:
    RuntimeInfo() = default;
    ~RuntimeInfo();

    RuntimeInfo(const RuntimeInfo&) = delete;
    RuntimeInfo& operator=(const RuntimeInfo&) = delete;
    RuntimeInfo(RuntimeInfo&& other) noexcept;
    RuntimeInfo& operator=(RuntimeInfo&& other) noexcept;

    static RuntimeInfo OpenOrCreate(const PrivateNamespace& name_space,
                                    const RuntimeIdentity& identity);

    std::wstring_view canonical_path() const noexcept { return canonical_path_; }

private:
    RuntimeInfo(HANDLE section, void* view, std::wstring canonical_path) noexcept;
    void Close() noexcept;

    HANDLE section_{};
    void* view_{};
    std::wstring canonical_path_;
};

class BrokerLease {
public:
    BrokerLease() = default;
    ~BrokerLease();
    BrokerLease(const BrokerLease&) = delete;
    BrokerLease& operator=(const BrokerLease&) = delete;
    BrokerLease(BrokerLease&& other) noexcept;
    BrokerLease& operator=(BrokerLease&& other) noexcept;

    static BrokerLease Connect(const std::filesystem::path& runtime_directory,
                               const std::filesystem::path& broker_executable);
    DWORD process_id() const noexcept { return process_id_; }
    std::vector<std::byte> Exchange(std::span<const std::byte> request) const;
    DesktopTransportClient& desktop_transport() noexcept { return desktop_transport_; }
    const DesktopTransportClient& desktop_transport() const noexcept { return desktop_transport_; }

private:
    BrokerLease(HANDLE section, void* view, HANDLE ready_event, HANDLE process,
                DWORD process_id, uint32_t channel_slot, HANDLE channel_section,
                void* channel_view, HANDLE request_event, HANDLE reply_event) noexcept;
    void Close() noexcept;

    HANDLE section_{};
    void* view_{};
    HANDLE ready_event_{};
    HANDLE process_{};
    DWORD process_id_{};
    uint32_t channel_slot_{};
    HANDLE channel_section_{};
    void* channel_view_{};
    HANDLE request_event_{};
    HANDLE reply_event_{};
    DesktopTransportClient desktop_transport_;
};

int RunBroker(const std::filesystem::path& runtime_directory);

} // namespace winand::ipc
