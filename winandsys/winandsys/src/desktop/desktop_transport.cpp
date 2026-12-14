#include "winand/desktop_transport.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace winand::ipc {
namespace {

constexpr uint64_t desktop_channel_magic = UINT64_C(0x57494e4445534b54); // WINDESKT

struct SharedDesktopChannel {
    uint64_t magic{};
    uint32_t version{};
    uint32_t byte_size{};
    uint32_t client_id{};
    uint32_t slot{};
    uint32_t generation{};
    volatile LONG closed{};
    uint32_t reserved{};
    uint64_t request_head{};
    uint64_t request_tail{};
    uint64_t event_head{};
    uint64_t event_tail{};
    uint64_t next_request_sequence{};
    uint64_t next_event_sequence{};
    std::array<DesktopRequestRecord, desktop_transport_queue_capacity> requests{};
    std::array<DesktopEventRecord, desktop_transport_queue_capacity> events{};
};

static_assert(std::is_standard_layout_v<SharedDesktopChannel>);
static_assert(sizeof(SharedDesktopChannel) < 1024 * 1024);

[[noreturn]] void fail(const char* operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const noexcept { return value_; }
    HANDLE release() noexcept { return std::exchange(value_, nullptr); }

private:
    HANDLE value_{};
};

class View {
public:
    explicit View(void* value = nullptr) noexcept : value_(value) {}
    ~View() { if (value_) UnmapViewOfFile(value_); }
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    void* get() const noexcept { return value_; }
    void* release() noexcept { return std::exchange(value_, nullptr); }

private:
    void* value_{};
};

std::wstring object_name(std::wstring_view alias, uint32_t slot,
                         uint32_t generation, std::wstring_view suffix) {
    if (alias.empty() || alias.size() > 96 || slot >= 32 || !generation)
        throw std::invalid_argument("Invalid desktop transport namespace or broker slot");
    return std::wstring(alias) + L"\\DesktopClient_" + std::to_wstring(slot) +
        L"_" + std::to_wstring(generation) + std::wstring(suffix);
}

bool valid_request_kind(DesktopRequestKind kind) noexcept {
    switch (kind) {
    case DesktopRequestKind::Input:
    case DesktopRequestKind::UpdateWindow:
    case DesktopRequestKind::FocusTask:
    case DesktopRequestKind::SetVisibility:
    case DesktopRequestKind::CloseTask:
    case DesktopRequestKind::QueryRunningTask:
    case DesktopRequestKind::RegisterRunningTask:
        return true;
    }
    return false;
}

bool valid_input_kind(DesktopInputKind kind) noexcept {
    switch (kind) {
    case DesktopInputKind::PointerMove:
    case DesktopInputKind::PointerButton:
    case DesktopInputKind::Wheel:
    case DesktopInputKind::Key:
    case DesktopInputKind::Text:
        return true;
    }
    return false;
}

bool valid_event_kind(DesktopEventKind kind) noexcept {
    switch (kind) {
    case DesktopEventKind::Input:
    case DesktopEventKind::TaskState:
    case DesktopEventKind::TaskClosed:
    case DesktopEventKind::Rejected:
        return true;
    }
    return false;
}

bool queue_valid(uint64_t head, uint64_t tail) noexcept {
    return tail >= head && tail - head <= desktop_transport_queue_capacity;
}

bool header_valid(const SharedDesktopChannel* channel, uint32_t client_id,
                  uint32_t slot, uint32_t generation) noexcept {
    return channel && channel->magic == desktop_channel_magic &&
        channel->version == desktop_transport_version &&
        channel->byte_size == sizeof(SharedDesktopChannel) &&
        channel->client_id == client_id && channel->slot == slot &&
        channel->generation == generation && channel->reserved == 0 &&
        channel->closed == 0 && queue_valid(channel->request_head, channel->request_tail) &&
        queue_valid(channel->event_head, channel->event_tail);
}

DesktopTransportResult acquire_mutex(HANDLE mutex, SharedDesktopChannel* channel,
    uint32_t client_id, uint32_t slot, uint32_t generation, DWORD timeout_ms) noexcept {
    const DWORD wait = WaitForSingleObject(mutex, timeout_ms);
    if (wait == WAIT_TIMEOUT) return DesktopTransportResult::TimedOut;
    if (wait == WAIT_FAILED) return DesktopTransportResult::Closed;
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return DesktopTransportResult::Closed;
    if (!header_valid(channel, client_id, slot, generation)) {
        if (channel) InterlockedExchange(&channel->closed, 1);
        ReleaseMutex(mutex);
        return channel && channel->closed ? DesktopTransportResult::Closed :
            DesktopTransportResult::InvalidState;
    }
    return DesktopTransportResult::Success;
}

void release_mutex(HANDLE mutex) noexcept { ReleaseMutex(mutex); }

template <typename Record>
bool can_coalesce_move(const Record& previous, const DesktopRequestRecord& incoming) {
    if constexpr (std::is_same_v<Record, DesktopRequestRecord>) {
        return previous.kind == DesktopRequestKind::Input &&
            previous.input_kind == DesktopInputKind::PointerMove &&
            incoming.kind == DesktopRequestKind::Input &&
            incoming.input_kind == DesktopInputKind::PointerMove &&
            previous.task_id == incoming.task_id;
    }
    return false;
}

template <typename Record>
DesktopTransportResult publish_record(SharedDesktopChannel* channel, HANDLE mutex,
    HANDLE ready_event, HANDLE space_event, uint32_t client_id, uint32_t slot,
    uint32_t generation, Record& record, bool request_queue, DWORD timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        const DWORD remaining = timeout_ms == INFINITE ? INFINITE :
            (GetTickCount64() >= deadline ? 0 : static_cast<DWORD>(deadline - GetTickCount64()));
        const auto locked = acquire_mutex(mutex, channel, client_id, slot, generation, remaining);
        if (locked != DesktopTransportResult::Success) return locked;

        uint64_t& head = request_queue ? channel->request_head : channel->event_head;
        uint64_t& tail = request_queue ? channel->request_tail : channel->event_tail;
        uint64_t& next_sequence = request_queue ? channel->next_request_sequence : channel->next_event_sequence;
        if (next_sequence == std::numeric_limits<uint64_t>::max()) {
            release_mutex(mutex);
            return DesktopTransportResult::InvalidState;
        }
        record.sequence = ++next_sequence;
        record.client_id = client_id;

        bool coalesced = false;
        if constexpr (std::is_same_v<Record, DesktopRequestRecord>) {
            if (request_queue && head < tail) {
                auto& previous = channel->requests[(tail - 1) % desktop_transport_queue_capacity];
                if (can_coalesce_move(previous, record)) {
                    record.size = sizeof(DesktopRequestRecord);
                    record.version = desktop_transport_version;
                    previous = record;
                    coalesced = true;
                }
            }
        }

        if (coalesced) {
            release_mutex(mutex);
            SetEvent(ready_event);
            return DesktopTransportResult::Coalesced;
        }
        if (tail - head >= desktop_transport_queue_capacity) {
            --next_sequence;
            release_mutex(mutex);
            if (timeout_ms == 0) return DesktopTransportResult::QueueFull;
            const DWORD wait = WaitForSingleObject(space_event, remaining);
            if (wait == WAIT_TIMEOUT) return DesktopTransportResult::QueueFull;
            if (wait == WAIT_FAILED) return DesktopTransportResult::Closed;
            continue;
        }

        record.size = sizeof(Record);
        record.version = desktop_transport_version;
        if constexpr (std::is_same_v<Record, DesktopRequestRecord>) {
            channel->requests[tail % desktop_transport_queue_capacity] = record;
        } else {
            channel->events[tail % desktop_transport_queue_capacity] = record;
        }
        MemoryBarrier();
        ++tail;
        release_mutex(mutex);
        if (!SetEvent(ready_event)) return DesktopTransportResult::Closed;
        return DesktopTransportResult::Success;
    }
}

template <typename Record>
DesktopTransportResult receive_record(SharedDesktopChannel* channel, HANDLE mutex,
    HANDLE ready_event, HANDLE space_event, uint32_t client_id, uint32_t slot,
    uint32_t generation, Record& record, bool request_queue, uint64_t last_sequence,
    DWORD timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        const DWORD remaining = timeout_ms == INFINITE ? INFINITE :
            (GetTickCount64() >= deadline ? 0 : static_cast<DWORD>(deadline - GetTickCount64()));
        const auto locked = acquire_mutex(mutex, channel, client_id, slot, generation, remaining);
        if (locked != DesktopTransportResult::Success) return locked;

        uint64_t& head = request_queue ? channel->request_head : channel->event_head;
        uint64_t& tail = request_queue ? channel->request_tail : channel->event_tail;
        if (head < tail) {
            if constexpr (std::is_same_v<Record, DesktopRequestRecord>) {
                record = channel->requests[head % desktop_transport_queue_capacity];
            } else {
                record = channel->events[head % desktop_transport_queue_capacity];
            }
            MemoryBarrier();
            ++head;
            release_mutex(mutex);
            SetEvent(space_event);
            const bool valid = [&] {
                if constexpr (std::is_same_v<Record, DesktopRequestRecord>)
                    return ValidateDesktopRequestRecord(record, last_sequence);
                else
                    return ValidateDesktopEventRecord(record, last_sequence);
            }();
            return valid ? DesktopTransportResult::Success :
                DesktopTransportResult::InvalidRecord;
        }

        release_mutex(mutex);
        if (timeout_ms == 0) return DesktopTransportResult::Empty;
        const DWORD wait = WaitForSingleObject(ready_event, remaining);
        if (wait == WAIT_TIMEOUT) return DesktopTransportResult::TimedOut;
        if (wait == WAIT_FAILED) return DesktopTransportResult::Closed;
    }
}

void close_handles(HANDLE& section, HANDLE& mutex, HANDLE& request_event,
    HANDLE& request_space_event, HANDLE& event_event, HANDLE& event_space_event,
    void*& view) noexcept {
    if (view) UnmapViewOfFile(view);
    view = nullptr;
    for (HANDLE* handle : {&event_space_event, &event_event, &request_space_event,
            &request_event, &mutex, &section}) {
        if (*handle) CloseHandle(*handle);
        *handle = nullptr;
    }
}

} // namespace

bool ValidateDesktopRequestRecord(const DesktopRequestRecord& record,
    uint64_t last_sequence) noexcept {
    if (record.size != sizeof(DesktopRequestRecord) ||
        record.version != desktop_transport_version || !record.sequence ||
        record.sequence <= last_sequence || !record.client_id ||
        !valid_request_kind(record.kind) || !valid_input_kind(record.input_kind) ||
        record.text_length > desktop_transport_text_capacity ||
        record.reserved[0] || record.reserved[1] || record.reserved[2]) return false;
    if (record.kind == DesktopRequestKind::UpdateWindow &&
        record.windowing_mode != DesktopWindowingMode::Fullscreen &&
        record.windowing_mode != DesktopWindowingMode::Freeform) return false;
    return true;
}

bool ValidateDesktopEventRecord(const DesktopEventRecord& record,
    uint64_t last_sequence) noexcept {
    if (record.size != sizeof(DesktopEventRecord) ||
        record.version != desktop_transport_version || !record.sequence ||
        record.sequence <= last_sequence || !record.client_id ||
        !valid_event_kind(record.kind) || !valid_input_kind(record.input_kind) ||
        record.text_length > desktop_transport_text_capacity ||
        record.reserved[0] || record.reserved[1] || record.reserved[2]) return false;
    return true;
}

DesktopTransportServer::~DesktopTransportServer() { Close(); }

DesktopTransportServer::DesktopTransportServer(DesktopTransportServer&& other) noexcept
    : section_(std::exchange(other.section_, nullptr)),
      mutex_(std::exchange(other.mutex_, nullptr)),
      request_event_(std::exchange(other.request_event_, nullptr)),
      request_space_event_(std::exchange(other.request_space_event_, nullptr)),
      event_event_(std::exchange(other.event_event_, nullptr)),
      event_space_event_(std::exchange(other.event_space_event_, nullptr)),
      view_(std::exchange(other.view_, nullptr)),
      client_id_(std::exchange(other.client_id_, 0)),
      slot_(std::exchange(other.slot_, 0)),
      generation_(std::exchange(other.generation_, 0)),
      last_request_sequence_(std::exchange(other.last_request_sequence_, 0)) {}

DesktopTransportServer& DesktopTransportServer::operator=(DesktopTransportServer&& other) noexcept {
    if (this != &other) {
        Close();
        section_ = std::exchange(other.section_, nullptr);
        mutex_ = std::exchange(other.mutex_, nullptr);
        request_event_ = std::exchange(other.request_event_, nullptr);
        request_space_event_ = std::exchange(other.request_space_event_, nullptr);
        event_event_ = std::exchange(other.event_event_, nullptr);
        event_space_event_ = std::exchange(other.event_space_event_, nullptr);
        view_ = std::exchange(other.view_, nullptr);
        client_id_ = std::exchange(other.client_id_, 0);
        slot_ = std::exchange(other.slot_, 0);
        generation_ = std::exchange(other.generation_, 0);
        last_request_sequence_ = std::exchange(other.last_request_sequence_, 0);
    }
    return *this;
}

void DesktopTransportServer::Close() noexcept {
    close_handles(section_, mutex_, request_event_, request_space_event_,
        event_event_, event_space_event_, view_);
    client_id_ = slot_ = generation_ = 0;
    last_request_sequence_ = 0;
}

DesktopTransportServer DesktopTransportServer::Open(std::wstring_view alias,
    uint32_t slot, uint32_t generation, uint32_t expected_client_id) {
    if (!expected_client_id) throw std::invalid_argument("Desktop client ID must be nonzero");
    DesktopTransportServer result;
    const auto prefix = object_name(alias, slot, generation, L"");
    Handle section(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, prefix.c_str()));
    if (!section.get()) fail("Open desktop transport section");
    Handle mutex(OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE,
        (prefix + L"Mutex").c_str()));
    Handle request_event(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
        (prefix + L"Request").c_str()));
    Handle request_space_event(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
        (prefix + L"RequestSpace").c_str()));
    Handle event_event(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
        (prefix + L"Event").c_str()));
    Handle event_space_event(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
        (prefix + L"EventSpace").c_str()));
    if (!mutex.get() || !request_event.get() || !request_space_event.get() ||
        !event_event.get() || !event_space_event.get()) fail("Open desktop transport events");
    View view(MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
        sizeof(SharedDesktopChannel)));
    if (!view.get()) fail("Map desktop transport section");
    auto* shared = static_cast<SharedDesktopChannel*>(view.get());
    if (!header_valid(shared, expected_client_id, slot, generation))
        throw std::runtime_error("Desktop transport section header is invalid");
    result.section_ = section.release();
    result.mutex_ = mutex.release();
    result.request_event_ = request_event.release();
    result.request_space_event_ = request_space_event.release();
    result.event_event_ = event_event.release();
    result.event_space_event_ = event_space_event.release();
    result.view_ = view.release();
    result.client_id_ = expected_client_id;
    result.slot_ = slot;
    result.generation_ = generation;
    return result;
}

DesktopTransportResult DesktopTransportServer::ReceiveRequest(
    DesktopRequestRecord& record, DWORD timeout_ms) {
    if (!view_ || !mutex_) return DesktopTransportResult::Closed;
    const auto result = receive_record(static_cast<SharedDesktopChannel*>(view_), mutex_,
        request_event_, request_space_event_, client_id_, slot_, generation_, record,
        true, last_request_sequence_, timeout_ms);
    if (result != DesktopTransportResult::Success &&
        result != DesktopTransportResult::InvalidRecord) return result;
    if (record.sequence > last_request_sequence_) last_request_sequence_ = record.sequence;
    if (result == DesktopTransportResult::InvalidRecord || record.client_id != client_id_)
        return DesktopTransportResult::InvalidRecord;
    return DesktopTransportResult::Success;
}

DesktopTransportResult DesktopTransportServer::SendEvent(DesktopEventRecord& record,
    DWORD timeout_ms) {
    if (!view_ || !mutex_) return DesktopTransportResult::Closed;
    return publish_record(static_cast<SharedDesktopChannel*>(view_), mutex_, event_event_,
        event_space_event_, client_id_, slot_, generation_, record, false, timeout_ms);
}

DesktopTransportClient::~DesktopTransportClient() { Close(); }

DesktopTransportClient::DesktopTransportClient(DesktopTransportClient&& other) noexcept
    : section_(std::exchange(other.section_, nullptr)),
      mutex_(std::exchange(other.mutex_, nullptr)),
      request_event_(std::exchange(other.request_event_, nullptr)),
      request_space_event_(std::exchange(other.request_space_event_, nullptr)),
      event_event_(std::exchange(other.event_event_, nullptr)),
      event_space_event_(std::exchange(other.event_space_event_, nullptr)),
      view_(std::exchange(other.view_, nullptr)),
      client_id_(std::exchange(other.client_id_, 0)),
      slot_(std::exchange(other.slot_, 0)),
      generation_(std::exchange(other.generation_, 0)),
      last_event_sequence_(std::exchange(other.last_event_sequence_, 0)) {}

DesktopTransportClient& DesktopTransportClient::operator=(DesktopTransportClient&& other) noexcept {
    if (this != &other) {
        Close();
        section_ = std::exchange(other.section_, nullptr);
        mutex_ = std::exchange(other.mutex_, nullptr);
        request_event_ = std::exchange(other.request_event_, nullptr);
        request_space_event_ = std::exchange(other.request_space_event_, nullptr);
        event_event_ = std::exchange(other.event_event_, nullptr);
        event_space_event_ = std::exchange(other.event_space_event_, nullptr);
        view_ = std::exchange(other.view_, nullptr);
        client_id_ = std::exchange(other.client_id_, 0);
        slot_ = std::exchange(other.slot_, 0);
        generation_ = std::exchange(other.generation_, 0);
        last_event_sequence_ = std::exchange(other.last_event_sequence_, 0);
    }
    return *this;
}

void DesktopTransportClient::Close() noexcept {
    if (view_ && mutex_ && client_id_) {
        auto* channel = static_cast<SharedDesktopChannel*>(view_);
        const DWORD lock_result = WaitForSingleObject(mutex_, 100);
        if (lock_result == WAIT_OBJECT_0 || lock_result == WAIT_ABANDONED) {
            if (header_valid(channel, client_id_, slot_, generation_))
                InterlockedExchange(&channel->closed, 1);
            ReleaseMutex(mutex_);
        }
        SetEvent(request_event_);
        SetEvent(request_space_event_);
        SetEvent(event_event_);
        SetEvent(event_space_event_);
    }
    close_handles(section_, mutex_, request_event_, request_space_event_,
        event_event_, event_space_event_, view_);
    client_id_ = slot_ = generation_ = 0;
    last_event_sequence_ = 0;
}

DesktopTransportClient DesktopTransportClient::Create(std::wstring_view alias,
    uint32_t slot, uint32_t generation, uint32_t client_id) {
    if (!client_id) throw std::invalid_argument("Desktop client ID must be nonzero");
    DesktopTransportClient result;
    const auto prefix = object_name(alias, slot, generation, L"");
    SetLastError(ERROR_SUCCESS);
    Handle section(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, static_cast<DWORD>(sizeof(SharedDesktopChannel)), prefix.c_str()));
    if (!section.get()) fail("Create desktop transport section");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
        throw std::runtime_error("Desktop transport channel already exists for this broker generation");
    Handle mutex(CreateMutexW(nullptr, FALSE, (prefix + L"Mutex").c_str()));
    Handle request_event(CreateEventW(nullptr, FALSE, FALSE, (prefix + L"Request").c_str()));
    Handle request_space_event(CreateEventW(nullptr, FALSE, FALSE,
        (prefix + L"RequestSpace").c_str()));
    Handle event_event(CreateEventW(nullptr, FALSE, FALSE, (prefix + L"Event").c_str()));
    Handle event_space_event(CreateEventW(nullptr, FALSE, FALSE,
        (prefix + L"EventSpace").c_str()));
    if (!mutex.get() || !request_event.get() || !request_space_event.get() ||
        !event_event.get() || !event_space_event.get()) fail("Create desktop transport events");
    View view(MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
        sizeof(SharedDesktopChannel)));
    if (!view.get()) fail("Map desktop transport section");
    auto* shared = static_cast<SharedDesktopChannel*>(view.get());
    std::memset(shared, 0, sizeof(*shared));
    shared->version = desktop_transport_version;
    shared->byte_size = sizeof(SharedDesktopChannel);
    shared->client_id = client_id;
    shared->slot = slot;
    shared->generation = generation;
    shared->magic = desktop_channel_magic;
    MemoryBarrier();

    result.section_ = section.release();
    result.mutex_ = mutex.release();
    result.request_event_ = request_event.release();
    result.request_space_event_ = request_space_event.release();
    result.event_event_ = event_event.release();
    result.event_space_event_ = event_space_event.release();
    result.view_ = view.release();
    result.client_id_ = client_id;
    result.slot_ = slot;
    result.generation_ = generation;
    return result;
}

DesktopTransportResult DesktopTransportClient::SendRequest(
    DesktopRequestRecord& record, DWORD timeout_ms) {
    if (!view_ || !mutex_ || !client_id_) return DesktopTransportResult::Closed;
    if (record.size != sizeof(record) || record.version != desktop_transport_version ||
        !valid_request_kind(record.kind) || !valid_input_kind(record.input_kind) ||
        record.text_length > desktop_transport_text_capacity || record.reserved[0] ||
        record.reserved[1] || record.reserved[2]) return DesktopTransportResult::InvalidRecord;
    auto* channel = static_cast<SharedDesktopChannel*>(view_);
    const auto result = publish_record(channel, mutex_, request_event_, request_space_event_,
        client_id_, slot_, generation_, record, true, timeout_ms);
    return result;
}

DesktopTransportResult DesktopTransportClient::ReceiveEvent(
    DesktopEventRecord& record, DWORD timeout_ms) {
    if (!view_ || !mutex_) return DesktopTransportResult::Closed;
    const auto result = receive_record(static_cast<SharedDesktopChannel*>(view_), mutex_,
        event_event_, event_space_event_, client_id_, slot_, generation_, record,
        false, last_event_sequence_, timeout_ms);
    if (result == DesktopTransportResult::Success) SetEvent(request_event_);
    if (result != DesktopTransportResult::Success &&
        result != DesktopTransportResult::InvalidRecord) return result;
    if (record.sequence > last_event_sequence_) last_event_sequence_ = record.sequence;
    if (result == DesktopTransportResult::InvalidRecord || record.client_id != client_id_)
        return DesktopTransportResult::InvalidRecord;
    return DesktopTransportResult::Success;
}

} // namespace winand::ipc
