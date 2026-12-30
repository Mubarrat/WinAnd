#pragma once

#include "winand/desktop_state.hpp"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <type_traits>

namespace winand::ipc {

inline constexpr uint32_t desktop_transport_version = 1;
inline constexpr size_t desktop_transport_queue_capacity = 64;
inline constexpr size_t desktop_transport_text_capacity = 128;

enum class DesktopRequestKind : uint16_t {
    Input,
    UpdateWindow,
    FocusTask,
    SetVisibility,
    CloseTask,
    // Ask the broker whether a task for the package named in `text` is
    // already running under this runtime. Success reply (TaskState) means
    // yes (and the existing task has been focused); NOT_FOUND means no.
    QueryRunningTask,
    // Register this process as the running instance of the package named
    // in `text` (single-instance announcement at launch). The broker
    // creates a task owned by this client; it is removed automatically
    // when the client disconnects.
    RegisterRunningTask,
};

enum class DesktopInputKind : uint16_t {
    PointerMove,
    PointerButton,
    Wheel,
    Key,
    Text,
};

enum class DesktopEventKind : uint16_t {
    Input,
    TaskState,
    TaskClosed,
    Rejected,
};

struct DesktopRequestRecord {
    DesktopRequestRecord() noexcept : size(static_cast<uint32_t>(sizeof(DesktopRequestRecord))) {}
    uint32_t size{};
    uint32_t version = desktop_transport_version;
    uint64_t sequence{};
    uint64_t task_id{};
    uint64_t expected_generation{};
    uint32_t client_id{};
    uint32_t display_id{};
    DesktopRequestKind kind = DesktopRequestKind::Input;
    DesktopInputKind input_kind = DesktopInputKind::PointerMove;
    uint32_t code{};
    uint32_t modifiers{};
    int32_t value_x{};
    int32_t value_y{};
    DesktopWindowingMode windowing_mode = DesktopWindowingMode::Fullscreen;
    uint8_t visible{};
    uint8_t reserved[3]{};
    DesktopBounds bounds{};
    uint32_t text_length{};
    std::array<char16_t, desktop_transport_text_capacity> text{};
};

struct DesktopEventRecord {
    DesktopEventRecord() noexcept : size(static_cast<uint32_t>(sizeof(DesktopEventRecord))) {}
    uint32_t size{};
    uint32_t version = desktop_transport_version;
    uint64_t sequence{};
    uint64_t task_id{};
    uint64_t generation{};
    uint32_t client_id{};
    uint32_t display_id{};
    DesktopEventKind kind = DesktopEventKind::Rejected;
    DesktopInputKind input_kind = DesktopInputKind::PointerMove;
    uint32_t status{};
    // Successful QueryRunningTask replies carry the task owner's Windows PID.
    // client_id identifies the receiving client, not the running task owner.
    uint32_t code{};
    uint32_t modifiers{};
    int32_t value_x{};
    int32_t value_y{};
    DesktopWindowingMode windowing_mode = DesktopWindowingMode::Fullscreen;
    uint8_t visible{};
    uint8_t reserved[3]{};
    DesktopBounds bounds{};
    uint32_t text_length{};
    std::array<char16_t, desktop_transport_text_capacity> text{};
};

static_assert(std::is_trivially_copyable_v<DesktopRequestRecord>);
static_assert(std::is_trivially_copyable_v<DesktopEventRecord>);

enum class DesktopTransportResult {
    Success,
    Coalesced,
    Empty,
    QueueFull,
    TimedOut,
    InvalidRecord,
    InvalidState,
    Closed,
};

bool ValidateDesktopRequestRecord(const DesktopRequestRecord& record,
                                  uint64_t last_sequence = 0) noexcept;
bool ValidateDesktopEventRecord(const DesktopEventRecord& record,
                                uint64_t last_sequence = 0) noexcept;

class DesktopTransportServer {
public:
    DesktopTransportServer() = default;
    ~DesktopTransportServer();
    DesktopTransportServer(const DesktopTransportServer&) = delete;
    DesktopTransportServer& operator=(const DesktopTransportServer&) = delete;
    DesktopTransportServer(DesktopTransportServer&& other) noexcept;
    DesktopTransportServer& operator=(DesktopTransportServer&& other) noexcept;

    static DesktopTransportServer Open(std::wstring_view namespace_alias,
        uint32_t slot, uint32_t generation, uint32_t expected_client_id);
    DesktopTransportResult ReceiveRequest(DesktopRequestRecord& record,
        DWORD timeout_ms = 0);
    DesktopTransportResult SendEvent(DesktopEventRecord& record,
        DWORD timeout_ms = 1000);
    HANDLE request_event() const noexcept { return request_event_; }
    uint32_t client_id() const noexcept { return client_id_; }

private:
    friend class DesktopTransportTestPeer;
    void Close() noexcept;
    HANDLE section_{};
    HANDLE mutex_{};
    HANDLE request_event_{};
    HANDLE request_space_event_{};
    HANDLE event_event_{};
    HANDLE event_space_event_{};
    void* view_{};
    uint32_t client_id_{};
    uint32_t slot_{};
    uint32_t generation_{};
    uint64_t last_request_sequence_{};
};

class DesktopTransportClient {
public:
    DesktopTransportClient() = default;
    ~DesktopTransportClient();
    DesktopTransportClient(const DesktopTransportClient&) = delete;
    DesktopTransportClient& operator=(const DesktopTransportClient&) = delete;
    DesktopTransportClient(DesktopTransportClient&& other) noexcept;
    DesktopTransportClient& operator=(DesktopTransportClient&& other) noexcept;

    static DesktopTransportClient Create(std::wstring_view namespace_alias,
        uint32_t slot, uint32_t generation, uint32_t client_id);
    DesktopTransportResult SendRequest(DesktopRequestRecord& record,
        DWORD timeout_ms = 1000);
    DesktopTransportResult ReceiveEvent(DesktopEventRecord& record,
        DWORD timeout_ms = 0);
    HANDLE event_event() const noexcept { return event_event_; }
    uint32_t client_id() const noexcept { return client_id_; }

private:
    friend class DesktopTransportTestPeer;
    void Close() noexcept;
    HANDLE section_{};
    HANDLE mutex_{};
    HANDLE request_event_{};
    HANDLE request_space_event_{};
    HANDLE event_event_{};
    HANDLE event_space_event_{};
    void* view_{};
    uint32_t client_id_{};
    uint32_t slot_{};
    uint32_t generation_{};
    uint64_t last_event_sequence_{};
};

} // namespace winand::ipc
