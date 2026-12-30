#include "winand/runtime_namespace.h"
#include "winand/runtime_services.h"
#include "winand/desktop_state.hpp"
#include "winand/binder_transport.h"
#include "winand/binder/aidl.hpp"
#include "winand/binder/commands.hpp"
#include "winand/binder/services/activity_client_controller.hpp"
#include "winand/binder/services/activity_task_manager.hpp"
#include "winand/binder/services/connectivity_manager.hpp"
#include "winand/binder/services/display_manager.hpp"
#include "winand/binder/services/job_scheduler.hpp"
#include "winand/binder/services/notification_manager.hpp"
#include "winand/binder/services/package_manager.hpp"
#include "winand/binder/services/window_manager.hpp"
#include "winand/binder/services/user_manager.hpp"
#include "winand/binder/services/surface_composer.hpp"
#include "winand/binder/services/sensor_server.hpp"
#include "winand/binder/services/activity_manager.hpp"
#include "winand/binder/services/locale_manager.hpp"
#include "winand/binder/services/input_method_manager.hpp"
#include "winand/binder/services/content_service.hpp"

#include <winsock2.h>
#include <afunix.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace winand::ipc {
namespace {

constexpr uint64_t broker_magic = UINT64_C(0x57494e42524f4b52); // WINBROKR
constexpr uint32_t broker_version = 4;
constexpr LONG broker_starting = 1;
constexpr LONG broker_ready = 2;
constexpr LONG broker_failed = 3;
constexpr LONG broker_stopping = 4;
constexpr DWORD broker_wait_ms = 20000;
constexpr ULONGLONG broker_idle_shutdown_ms = 5000;
constexpr size_t broker_slot_count = 32;
constexpr size_t channel_capacity = 1024 * 1024;
constexpr uint64_t channel_magic = UINT64_C(0x57494e424348414e); // WINBCHAN
constexpr uint32_t channel_version = 2;

void trace_vsync(const char* text) noexcept {
    static const std::wstring path = [] {
        wchar_t configured[MAX_PATH]{};
        const DWORD length = GetEnvironmentVariableW(
            L"WINAND_SURFACE_TRACE_PATH", configured, MAX_PATH);
        if (length && length < MAX_PATH) return std::wstring(configured, length);
        wchar_t directory[MAX_PATH]{};
        wchar_t generated[MAX_PATH]{};
        const DWORD directory_length = GetTempPathW(MAX_PATH, directory);
        if (!directory_length || directory_length >= MAX_PATH ||
            !GetTempFileNameW(directory, L"wvs", 0, generated)) return std::wstring{};
        return std::wstring(generated);
    }();
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(file);
}

struct BrokerSlot {
    volatile LONG claimed;
    volatile LONG owner_pid;
    volatile LONG generation;
    volatile LONG request_pending;
    volatile LONG reply_ready;
};

struct BrokerControl {
    uint64_t magic;
    uint32_t version;
    volatile LONG state;
    volatile LONG process_id;
    volatile LONG launcher_lock;
    BrokerSlot slots[broker_slot_count];
};

struct BinderChannel {
    uint64_t magic;
    uint32_t version;
    uint32_t capacity;
    uint32_t owner_pid;
    uint32_t request_thread_id;
    volatile LONG request_length;
    volatile LONG reply_length;
    volatile LONG request_sequence;
    volatile LONG reply_sequence;
    volatile LONG status;
    uint32_t reserved;
    alignas(8) std::byte request[channel_capacity];
    alignas(8) std::byte reply[channel_capacity];
};

static_assert(sizeof(BrokerControl) <= 4096);
static_assert(sizeof(BinderChannel) <= 2 * channel_capacity + 4096);

std::wstring slot_name(std::wstring_view base, size_t slot, std::wstring_view suffix) {
    wchar_t number[16]{};
    swprintf_s(number, L"%02zu", slot);
    return std::wstring(base) + L"BinderClient_" + number + std::wstring(suffix);
}

uint32_t load_u32(const std::byte* source) noexcept {
    uint32_t value{};
    std::memcpy(&value, source, sizeof(value));
    return value;
}

void append_u32(std::vector<std::byte>& destination, uint32_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

void append_string16(std::vector<std::byte>& destination, std::u16string_view value) {
    append_u32(destination, static_cast<uint32_t>(value.size()));
    const auto* bytes = reinterpret_cast<const std::byte*>(value.data());
    destination.insert(destination.end(), bytes, bytes + value.size() * sizeof(char16_t));
    append_u32(destination, 0);
    while (destination.size() % 4) destination.push_back(std::byte{0});
}

using BinderTransactionData64 = binder::kernel::BinderTransactionData64;

using BuiltinReplyFn = bool (*)(binder::BuiltinReplyContext&, uint32_t, uint32_t,
                                std::span<const std::byte>, std::vector<std::byte>&,
                                uint32_t, binder::BuiltinReplyMetadata&);
using BuiltinReplyMetadata = binder::BuiltinReplyMetadata;

struct BuiltinServiceDefinition {
    BuiltinReplyFn reply{};
    BuiltinReplyFn related_reply{};
};

template <typename Service>
bool ReplyBuiltinService(binder::BuiltinReplyContext& context, uint32_t caller_pid,
                         uint32_t code, std::span<const std::byte> parcel,
                         std::vector<std::byte>& result, uint32_t related_handle,
                         BuiltinReplyMetadata& metadata) {
    if constexpr (requires {
        Service::ReplyWithContext(code, parcel, result, related_handle, caller_pid,
                                  context, metadata);
    }) {
        return Service::ReplyWithContext(code, parcel, result, related_handle,
                                         caller_pid, context, metadata);
    } else
    if constexpr (requires {
        Service::ReplyWithController(code, parcel, related_handle, result,
                                     metadata.data_size, metadata.offsets_size,
                                     metadata.offsets_offset);
    }) {
        return Service::ReplyWithController(code, parcel, related_handle, result,
                                            metadata.data_size, metadata.offsets_size,
                                            metadata.offsets_offset);
    } else {
        const bool replied = Service::Reply(code, parcel, result);
        if (replied) metadata.data_size = result.size();
        return replied;
    }
}

using BuiltinServiceRegistry = binder::ServiceMap<
    binder::ServiceEntry<"activity", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinActivityManager>, nullptr}>,
    binder::ServiceEntry<"activity_task", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinActivityTaskManager>,
        &ReplyBuiltinService<binder::BuiltinActivityClientController>}>,
    binder::ServiceEntry<"connectivity", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinConnectivityManager>, nullptr}>,
    binder::ServiceEntry<"content", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinContentService>, nullptr}>,
    binder::ServiceEntry<"display", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinDisplayManager>, nullptr}>,
    binder::ServiceEntry<"SurfaceFlingerAIDL", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinSurfaceComposer>,
        &ReplyBuiltinService<binder::BuiltinDisplayEventConnection>}>,
    binder::ServiceEntry<"jobscheduler", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinJobScheduler>, nullptr}>,
    binder::ServiceEntry<"input_method", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinInputMethodManager>, nullptr}>,
    binder::ServiceEntry<"locale", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinLocaleManager>, nullptr}>,
    binder::ServiceEntry<"notification", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinNotificationManager>, nullptr}>,
    binder::ServiceEntry<"package", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinPackageManager>, nullptr}>,
    binder::ServiceEntry<"sensorservice", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinSensorServer>, nullptr}>,
    binder::ServiceEntry<"window", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinWindowManager>,
        &ReplyBuiltinService<binder::BuiltinWindowSession>}>,
    binder::ServiceEntry<"user", BuiltinServiceDefinition{
        &ReplyBuiltinService<binder::BuiltinUserManager>, nullptr}>>;

static_assert(BuiltinServiceRegistry::Find("display")->reply ==
              &ReplyBuiltinService<binder::BuiltinDisplayManager>);

struct BinderServiceNode {
    uint64_t id{};
    uint32_t owner_pid{};
    uint32_t flags{};
    uint64_t binder{};
    uint64_t cookie{};
    uint32_t stability{binder::kernel::stability_system};
    BuiltinReplyFn builtin_reply{};
    uint64_t related_node_id{};
};

struct BinderDelivery {
    uint32_t command{};
    uint64_t command_value{};
    BinderTransactionData64 transaction{};
    std::vector<std::byte> payload;
    uint64_t transaction_id{};
    uint32_t sender_thread_id{};
};

struct BinderPendingCall {
    uint32_t caller_pid{};
    uint32_t caller_thread_id{};
    uint32_t code{};
    uint32_t flags{};
    uint64_t transaction_id{};
};

struct BinderDeathRegistration {
    uint64_t node_id{};
    uint64_t cookie{};
};

struct BinderServiceNotification {
    uint32_t pid{};
    uint64_t callback_node_id{};
};

struct BinderDisplayEventChannel {
    BinderDisplayEventChannel(SOCKET sender_socket, uint32_t owner,
                              uint32_t connection)
        : sender(sender_socket), owner_pid(owner), connection_handle(connection) {}

    ~BinderDisplayEventChannel() {
        worker.request_stop();
        wake.notify_all();
        if (worker.joinable()) worker.join();
        if (sender != INVALID_SOCKET) closesocket(sender);
    }

    SOCKET sender = INVALID_SOCKET;
    uint32_t owner_pid{};
    uint32_t connection_handle{};
    std::mutex mutex;
    std::condition_variable_any wake;
    bool request_pending{};
    uint64_t request_count{};
    uint64_t next_sequence{};
    std::jthread worker;
};

struct BinderBrokerState : binder::BuiltinReplyContext {
    DesktopState desktop_state;
    std::map<std::u16string, BinderServiceNode, std::less<>> services;
    std::map<uint64_t, BinderServiceNode> nodes;
    std::map<std::tuple<uint32_t, uint64_t, uint64_t>, uint64_t> local_nodes;
    std::map<std::pair<uint32_t, uint64_t>, uint32_t> node_handles;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> handles;
    std::map<std::pair<uint32_t, uint32_t>, BinderDeathRegistration> death_notifications;
    std::map<uint32_t, uint64_t> surface_composer_clients;
    std::map<uint32_t, int32_t> desktop_task_resizeable_modes;
    int32_t desktop_windowing_mode = 5;
    uint32_t next_surface_layer_id{1};
    std::map<std::u16string, std::vector<BinderServiceNotification>, std::less<>> notifications;
    std::map<uint32_t, uint32_t> next_handle;
    std::map<uint32_t, std::deque<BinderDelivery>> incoming;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<BinderPendingCall>> pending_calls;
    std::map<std::pair<uint32_t, uint32_t>, std::shared_ptr<BinderDisplayEventChannel>>
        display_event_channels;
    uint64_t next_node_id{1};
    uint64_t next_transaction_id{1};

    uint32_t CreateDisplayEventConnection(uint32_t caller_pid) override;
    bool CreateDisplayEventChannel(uint32_t caller_pid, uint32_t connection_handle,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) override;
    bool RequestNextVsync(uint32_t caller_pid,
        uint32_t connection_handle) override;
    bool CreateSurfaceComposerClient(uint32_t caller_pid,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) override;
    bool CreateSurfaceComposerLayer(uint32_t caller_pid, uint32_t client_handle,
        std::string_view name, std::vector<std::byte>& parcel,
        BuiltinReplyMetadata& metadata) override;

    std::optional<DesktopTaskSnapshot> CreateDesktopTask(uint32_t caller_pid,
        const std::string& package_name,
        const std::string& activity_component) override;
    bool FocusDesktopTask(uint32_t task_id) override;
    bool CloseDesktopTask(uint32_t task_id) override;
    bool ResizeDesktopTask(uint32_t task_id, DesktopBounds bounds,
        DesktopWindowingMode mode, int32_t resize_mode) override;
    bool SetDesktopTaskResizable(uint32_t task_id, int32_t resizeable_mode) override;
    std::vector<DesktopTaskSnapshot> ListDesktopTasks(uint32_t display_id) override;
    std::pair<uint32_t, uint32_t> DesktopDisplaySize(uint32_t display_id) override;
    int32_t GetDesktopWindowingMode(uint32_t display_id) override;
    bool SetDesktopWindowingMode(uint32_t display_id, int32_t windowing_mode) override;
    std::optional<DesktopTaskSnapshot> FindDesktopTaskForClient(
        uint32_t caller_pid) override;

    const BinderServiceNode* local_node(uint32_t pid, uint64_t binder, uint64_t cookie,
                                        uint32_t flags,
                                        uint32_t stability = binder::kernel::stability_system) {
        const auto key = std::tuple{pid, binder, cookie};
        if (const auto found = local_nodes.find(key); found != local_nodes.end()) {
            const auto node = nodes.find(found->second);
            if (node != nodes.end()) return &node->second;
        }
        if (!binder || next_node_id == UINT64_MAX) return nullptr;
        BinderServiceNode node{next_node_id++, pid, flags, binder, cookie};
        node.stability = stability;
        nodes.insert_or_assign(node.id, node);
        local_nodes.insert_or_assign(key, node.id);
        return &nodes.find(node.id)->second;
    }

    uint32_t handle_for(uint32_t pid, uint64_t node_id) {
        const auto key = std::pair{pid, node_id};
        if (const auto found = node_handles.find(key); found != node_handles.end()) return found->second;
        auto& next = next_handle[pid];
        if (next < 1) next = 1;
        if (next == UINT32_MAX) throw std::runtime_error("Binder handle space exhausted");
        const uint32_t value = next++;
        node_handles.emplace(key, value);
        handles.emplace(std::pair{pid, value}, node_id);
        return value;
    }

    const BinderServiceNode* resolve_handle(uint32_t pid, uint32_t handle) const {
        const auto found = handles.find({pid, handle});
        if (found == handles.end()) return nullptr;
        const auto node = nodes.find(found->second);
        if (node != nodes.end()) return &node->second;
        for (const auto& [name, service] : services) {
            static_cast<void>(name);
            if (service.id == found->second) return &service;
        }
        return nullptr;
    }

    void register_builtin_service(std::u16string_view name,
                                  const BuiltinServiceDefinition& definition) {
        if (services.contains(name) || !definition.reply) return;

        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_reply = definition.reply;
        if (definition.related_reply) {
            BinderServiceNode related{};
            related.id = next_node_id++;
            related.builtin_reply = definition.related_reply;
            nodes.emplace(related.id, related);
            service.related_node_id = related.id;
        }
        const auto [entry, inserted] = services.emplace(std::u16string(name), service);
        if (inserted) notify_service(entry->first, entry->second);
    }

    void notify_service(std::u16string_view name, const BinderServiceNode& service) {
        const auto found = notifications.find(name);
        if (found == notifications.end()) return;

        for (const auto& registration : found->second) {
            const auto callback = nodes.find(registration.callback_node_id);
            if (callback == nodes.end()) continue;

            BinderDelivery delivery{};
            delivery.command = binder::kernel::br_transaction;
            delivery.transaction.target_handle = callback->second.binder;
            delivery.transaction.code = 1; // IServiceCallback.onRegistration
            delivery.transaction.flags = 1; // One-way callback.
            delivery.transaction.sender_pid = GetCurrentProcessId();
            append_u32(delivery.payload, 0); // Strict-mode policy.
            append_u32(delivery.payload, UINT32_MAX); // Work-source UID.
            append_u32(delivery.payload, binder::kernel::system_interface_token);
            append_string16(delivery.payload, u"android.os.IServiceCallback");
            append_string16(delivery.payload, name);

            const uint64_t object_position = delivery.payload.size();
            const bool local = service.owner_pid == registration.pid;
            append_u32(delivery.payload, local ? binder::kernel::binder_object_type
                                               : binder::kernel::handle_object_type);
            append_u32(delivery.payload, local ? service.flags : 0);
            append_u64(delivery.payload, local ? service.binder
                : handle_for(registration.pid, service.id));
            append_u64(delivery.payload, local ? service.cookie : 0);
            append_u32(delivery.payload, service.stability);
            delivery.transaction.data_size = object_position +
                sizeof(binder::kernel::FlatBinderObject64) + sizeof(uint32_t);
            delivery.transaction.offsets_size = sizeof(uint64_t);
            delivery.transaction.offsets = delivery.transaction.data_size;
            append_u64(delivery.payload, object_position);
            enqueue(std::move(delivery), registration.pid);
        }
    }

    void remove_process(uint32_t pid) {
        desktop_state.RemoveClient(pid);
        surface_composer_clients.erase(pid);
        std::vector<uint64_t> dead_nodes;
        for (const auto& [node_id, node] : nodes) {
            if (node.owner_pid == pid) dead_nodes.push_back(node_id);
        }
        for (const auto& [name, service] : services) {
            static_cast<void>(name);
            if (service.owner_pid == pid &&
                std::find(dead_nodes.begin(), dead_nodes.end(), service.id) == dead_nodes.end())
                dead_nodes.push_back(service.id);
        }
        std::erase_if(services, [pid](const auto& entry) {
            return entry.second.owner_pid == pid;
        });
        std::erase_if(nodes, [pid](const auto& entry) {
            return entry.second.owner_pid == pid;
        });
        std::erase_if(local_nodes, [pid](const auto& entry) {
            return std::get<0>(entry.first) == pid;
        });
        for (auto iterator = notifications.begin(); iterator != notifications.end();) {
            std::erase_if(iterator->second, [pid, &dead_nodes](const auto& registration) {
                return registration.pid == pid ||
                    std::find(dead_nodes.begin(), dead_nodes.end(),
                              registration.callback_node_id) != dead_nodes.end();
            });
            if (iterator->second.empty()) iterator = notifications.erase(iterator);
            else ++iterator;
        }
        for (auto iterator = death_notifications.begin(); iterator != death_notifications.end();) {
            const auto handle = handles.find(iterator->first);
            if (iterator->first.first == pid || handle == handles.end() ||
                std::find(dead_nodes.begin(), dead_nodes.end(), iterator->second.node_id) != dead_nodes.end()) {
                if (iterator->first.first != pid && handle != handles.end() &&
                    std::find(dead_nodes.begin(), dead_nodes.end(), iterator->second.node_id) != dead_nodes.end()) {
                    BinderDelivery delivery{};
                    delivery.command = binder::kernel::br_dead_binder;
                    delivery.command_value = iterator->second.cookie;
                    enqueue(std::move(delivery), iterator->first.first);
                }
                iterator = death_notifications.erase(iterator);
            } else {
                ++iterator;
            }
        }
        std::erase_if(node_handles, [pid, &dead_nodes](const auto& entry) {
            return entry.first.first == pid ||
                std::find(dead_nodes.begin(), dead_nodes.end(), entry.first.second) != dead_nodes.end();
        });
        std::erase_if(handles, [pid, &dead_nodes](const auto& entry) {
            return entry.first.first == pid ||
                std::find(dead_nodes.begin(), dead_nodes.end(), entry.second) != dead_nodes.end();
        });
        if (const auto pending = incoming.find(pid); pending != incoming.end()) {
            for (const BinderDelivery& delivery : pending->second) {
                if (delivery.transaction_id && delivery.transaction.sender_pid != pid) {
                    BinderDelivery dead_reply{};
                    dead_reply.command = binder::kernel::br_dead_reply;
                    enqueue(std::move(dead_reply), delivery.transaction.sender_pid);
                }
            }
            incoming.erase(pending);
        }
        for (auto& [target_pid, queue] : incoming) {
            static_cast<void>(target_pid);
            std::erase_if(queue, [pid](const BinderDelivery& delivery) {
                return delivery.transaction.sender_pid == pid;
            });
        }
        for (auto iterator = pending_calls.begin(); iterator != pending_calls.end();) {
            if (iterator->first.first == pid) {
                for (const BinderPendingCall& call : iterator->second) {
                    BinderDelivery delivery{};
                    delivery.command = binder::kernel::br_dead_reply;
                    enqueue(std::move(delivery), call.caller_pid);
                }
                iterator = pending_calls.erase(iterator);
            } else {
                std::erase_if(iterator->second, [pid](const BinderPendingCall& call) {
                    return call.caller_pid == pid;
                });
                if (iterator->second.empty()) iterator = pending_calls.erase(iterator);
                else ++iterator;
            }
        }
        std::erase_if(display_event_channels, [pid](const auto& entry) {
            return entry.first.first == pid;
        });
        next_handle.erase(pid);
    }

    void enqueue(BinderDelivery delivery, uint32_t recipient_pid) {
        incoming[recipient_pid].push_back(std::move(delivery));
    }

    void requeue(BinderDelivery delivery, uint32_t recipient_pid) {
        incoming[recipient_pid].push_front(std::move(delivery));
    }

    std::optional<BinderDelivery> take_delivery(uint32_t pid) {
        const auto found = incoming.find(pid);
        if (found == incoming.end() || found->second.empty()) return std::nullopt;
        BinderDelivery delivery = std::move(found->second.front());
        found->second.pop_front();
        if (found->second.empty()) incoming.erase(found);
        return delivery;
    }
};

namespace {

struct NativeSocket {
    SOCKET value = INVALID_SOCKET;
    ~NativeSocket() { if (value != INVALID_SOCKET) closesocket(value); }
    SOCKET release() noexcept { return std::exchange(value, INVALID_SOCKET); }
};

struct UnixSocketPair {
    NativeSocket first;
    NativeSocket second;
    wchar_t path[MAX_PATH]{};
    bool path_created = false;

    ~UnixSocketPair() {
        if (path_created) DeleteFileW(path);
    }
};

bool initialize_winsock() {
    static const bool initialized = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return initialized;
}

bool create_unix_socket_pair(UnixSocketPair& pair) {
    if (!initialize_winsock()) return false;
    const DWORD temp_length = GetTempPathW(MAX_PATH, pair.path);
    if (!temp_length || temp_length >= MAX_PATH - 24) return false;
    wchar_t generated[MAX_PATH]{};
    if (!GetTempFileNameW(pair.path, L"wvs", 0, generated)) return false;
    if (!DeleteFileW(generated)) return false;
    wcscpy_s(pair.path, generated);

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const int path_length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        pair.path, -1, address.sun_path, sizeof(address.sun_path), nullptr, nullptr);
    if (!path_length) return false;
    const int address_size = static_cast<int>(offsetof(sockaddr_un, sun_path)) + path_length;
    const auto open_socket = [] {
        return WSASocketW(AF_UNIX, SOCK_STREAM, 0, nullptr, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    };
    NativeSocket listener{open_socket()};
    if (listener.value == INVALID_SOCKET ||
        bind(listener.value, reinterpret_cast<const sockaddr*>(&address), address_size) == SOCKET_ERROR)
        return false;
    pair.path_created = true;
    if (listen(listener.value, 1) == SOCKET_ERROR) return false;
    pair.first.value = open_socket();
    if (pair.first.value == INVALID_SOCKET ||
        connect(pair.first.value, reinterpret_cast<const sockaddr*>(&address), address_size) == SOCKET_ERROR)
        return false;
    pair.second.value = accept(listener.value, nullptr, nullptr);
    return pair.second.value != INVALID_SOCKET;
}

void append_bytes(std::vector<std::byte>& destination, const void* source, size_t size) {
    const auto* bytes = static_cast<const std::byte*>(source);
    destination.insert(destination.end(), bytes, bytes + size);
}

uint64_t monotonic_now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void start_vsync_source(const std::shared_ptr<BinderDisplayEventChannel>& channel) {
    BinderDisplayEventChannel* const source = channel.get();
    channel->worker = std::jthread([source](std::stop_token stop) {
        constexpr int64_t frame_interval_ns = 16'666'667;
        constexpr auto frame_interval = std::chrono::nanoseconds(frame_interval_ns);
        auto next_vsync = std::chrono::steady_clock::time_point{};
        while (!stop.stop_requested()) {
            std::unique_lock lock(source->mutex);
            if (!source->wake.wait(lock, stop, [source] {
                    return source->request_pending;
                })) return;
            source->request_pending = false;
            const auto now = std::chrono::steady_clock::now();
            next_vsync = (next_vsync > now ? next_vsync : now) + frame_interval;
            const auto sequence = source->next_sequence++;
            lock.unlock();

            std::this_thread::sleep_until(next_vsync);
            if (stop.stop_requested()) return;

            std::array<std::byte, 224> event{};
            const uint32_t type = UINT32_C(0x7673796e); // DISPLAY_EVENT_VSYNC
            const int64_t timestamp = static_cast<int64_t>(monotonic_now_ns());
            const uint32_t timeline_count = 1;
            const int64_t deadline = timestamp + frame_interval_ns;
            const int64_t expected_present = deadline;
            std::memcpy(event.data(), &type, sizeof(type));
            std::memcpy(event.data() + 16, &timestamp, sizeof(timestamp));
            const uint32_t frame = static_cast<uint32_t>(sequence);
            std::memcpy(event.data() + 24, &frame, sizeof(frame));
            std::memcpy(event.data() + 32, &frame_interval_ns, sizeof(frame_interval_ns));
            const uint32_t preferred_timeline = 0;
            std::memcpy(event.data() + 40, &preferred_timeline, sizeof(preferred_timeline));
            std::memcpy(event.data() + 44, &timeline_count, sizeof(timeline_count));
            const uint32_t queued_buffers = 0;
            std::memcpy(event.data() + 48, &queued_buffers, sizeof(queued_buffers));
            std::memcpy(event.data() + 56, &sequence, sizeof(sequence));
            std::memcpy(event.data() + 64, &deadline, sizeof(deadline));
            std::memcpy(event.data() + 72, &expected_present, sizeof(expected_present));
            size_t offset = 0;
            bool sent_all = true;
            while (offset < event.size() && !stop.stop_requested()) {
                const int sent = send(source->sender,
                    reinterpret_cast<const char*>(event.data() + offset),
                    static_cast<int>(event.size() - offset), 0);
                if (sent > 0) {
                    offset += static_cast<size_t>(sent);
                    continue;
                }
                if (sent == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
                    WSAPOLLFD writable{source->sender, POLLWRNORM, 0};
                    const int ready = WSAPoll(&writable, 1, 50);
                    if (ready >= 0) continue;
                    if (WSAGetLastError() == WSAEINTR) continue;
                }
                sent_all = false;
                break;
            }
            if (sequence == 0) {
                std::fprintf(stderr, "[WinAnd binder.vsync] first requested DISPLAY_EVENT_VSYNC send pid=%lu connection=%u bytes=%zu success=%u error=%d\n",
                    static_cast<unsigned long>(source->owner_pid),
                    source->connection_handle, offset, sent_all ? 1U : 0U,
                    sent_all ? 0 : WSAGetLastError());
                char trace[192]{};
                std::snprintf(trace, sizeof(trace),
                    "first_requested_send pid=%lu connection=%u bytes=%zu success=%u error=%d\n",
                    static_cast<unsigned long>(source->owner_pid),
                    source->connection_handle, offset, sent_all ? 1U : 0U,
                    sent_all ? 0 : WSAGetLastError());
                trace_vsync(trace);
            }
            char trace[192]{};
            std::snprintf(trace, sizeof(trace),
                "vsync_sent pid=%lu connection=%u sequence=%llu bytes=%zu success=%u\n",
                static_cast<unsigned long>(source->owner_pid),
                source->connection_handle,
                static_cast<unsigned long long>(sequence), offset,
                sent_all ? 1U : 0U);
            trace_vsync(trace);
            if (!sent_all) return;
        }
    });
}

} // namespace

uint32_t BinderBrokerState::CreateDisplayEventConnection(uint32_t caller_pid) {
    if (!caller_pid || next_node_id == UINT64_MAX) return 0;
    BinderServiceNode connection{};
    connection.id = next_node_id++;
    connection.owner_pid = caller_pid;
    connection.related_node_id = connection.id;
    connection.builtin_reply =
        &ReplyBuiltinService<binder::BuiltinDisplayEventConnection>;
    if (!nodes.emplace(connection.id, connection).second) return 0;
    return handle_for(caller_pid, connection.id);
}

bool BinderBrokerState::CreateDisplayEventChannel(uint32_t caller_pid,
    uint32_t connection_handle,
    std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) {
    if (!caller_pid || !connection_handle ||
        display_event_channels.contains({caller_pid, connection_handle})) return false;
    UnixSocketPair sockets;
    if (!create_unix_socket_pair(sockets)) return false;

    u_long nonblocking = 1;
    if (ioctlsocket(sockets.first.value, FIONBIO, &nonblocking) == SOCKET_ERROR ||
        ioctlsocket(sockets.second.value, FIONBIO, &nonblocking) == SOCKET_ERROR)
        return false;
    WSAPROTOCOL_INFOW receive_info{};
    WSAPROTOCOL_INFOW send_info{};
    if (WSADuplicateSocketW(sockets.second.value, caller_pid, &receive_info) == SOCKET_ERROR ||
        WSADuplicateSocketW(sockets.first.value, caller_pid, &send_info) == SOCKET_ERROR)
        return false;

    metadata.ancillary.clear();
    BinderTransportAncillaryHeader auxiliary_header{2,
        2 * sizeof(BinderTransportFdRecord)};
    append_bytes(metadata.ancillary, &auxiliary_header, sizeof(auxiliary_header));
    const uint32_t receive_info_offset = sizeof(auxiliary_header) +
        2 * sizeof(BinderTransportFdRecord);
    const uint32_t send_info_offset = receive_info_offset + sizeof(receive_info);
    const uint64_t receive_object_offset = parcel.size();
    const uint64_t send_object_offset = receive_object_offset +
        sizeof(binder::kernel::FlatBinderObject64);
    const std::array records{
        BinderTransportFdRecord{receive_object_offset, receive_info_offset,
            sizeof(receive_info), binder_transport_fd_fixed_224_byte_records, 0},
        BinderTransportFdRecord{send_object_offset, send_info_offset,
            sizeof(send_info), binder_transport_fd_fixed_224_byte_records, 0}};
    append_bytes(metadata.ancillary, records.data(), sizeof(records));
    append_bytes(metadata.ancillary, &receive_info, sizeof(receive_info));
    append_bytes(metadata.ancillary, &send_info, sizeof(send_info));

    const uint64_t first_object = parcel.size();
    const uint64_t second_object = first_object + sizeof(binder::kernel::FlatBinderObject64);
    append_u32(parcel, binder::kernel::file_descriptor_object_type);
    append_u32(parcel, 0);
    append_u32(parcel, 0); // Replaced with a guest descriptor by libbionic-win.
    append_u32(parcel, 0);
    append_u64(parcel, 0);
    append_u32(parcel, binder::kernel::file_descriptor_object_type);
    append_u32(parcel, 0);
    append_u32(parcel, 0); // Replaced with a guest descriptor by libbionic-win.
    append_u32(parcel, 0);
    append_u64(parcel, 0);

    metadata.data_size = parcel.size();
    metadata.offsets_size = 2 * sizeof(uint64_t);
    while (parcel.size() % alignof(uint64_t)) parcel.push_back(std::byte{0});
    metadata.offsets_offset = parcel.size();
    append_u64(parcel, first_object);
    append_u64(parcel, second_object);

    auto channel = std::make_shared<BinderDisplayEventChannel>(
        sockets.first.release(), caller_pid, connection_handle);
    std::fprintf(stderr,
        "[WinAnd binder.vsync] display event channel created for pid=%lu connection=%u\n",
        static_cast<unsigned long>(caller_pid), connection_handle);
    char trace[160]{};
    std::snprintf(trace, sizeof(trace), "channel_created pid=%lu connection=%u\n",
        static_cast<unsigned long>(caller_pid), connection_handle);
    trace_vsync(trace);
    start_vsync_source(channel);
    display_event_channels.emplace(std::pair{caller_pid, connection_handle},
        std::move(channel));
    return true;
}

bool BinderBrokerState::RequestNextVsync(uint32_t caller_pid,
    uint32_t connection_handle) {
    const auto channel = display_event_channels.find({caller_pid, connection_handle});
    if (channel == display_event_channels.end()) return false;
    bool already_pending = false;
    uint64_t request_count{};
    {
        std::lock_guard lock(channel->second->mutex);
        already_pending = channel->second->request_pending;
        channel->second->request_pending = true;
        request_count = ++channel->second->request_count;
    }
    char trace[192]{};
    std::snprintf(trace, sizeof(trace),
        "vsync_requested pid=%lu connection=%u count=%llu coalesced=%u\n",
        static_cast<unsigned long>(caller_pid), connection_handle,
        static_cast<unsigned long long>(request_count),
        already_pending ? 1U : 0U);
    trace_vsync(trace);
    channel->second->wake.notify_one();
    return true;
}

bool BinderBrokerState::CreateSurfaceComposerClient(uint32_t caller_pid,
    std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) {
    if (!caller_pid) return false;
    uint64_t node_id{};
    if (const auto existing = surface_composer_clients.find(caller_pid);
        existing != surface_composer_clients.end()) {
        node_id = existing->second;
    } else {
        if (next_node_id == UINT64_MAX) return false;
        BinderServiceNode client{};
        client.id = next_node_id++;
        client.owner_pid = caller_pid;
        client.builtin_reply = &ReplyBuiltinService<binder::BuiltinSurfaceComposerClient>;
        client.related_node_id = client.id;
        node_id = client.id;
        nodes.emplace(client.id, std::move(client));
        surface_composer_clients.emplace(caller_pid, node_id);
    }
    const uint32_t client_handle = handle_for(caller_pid, node_id);
    parcel.clear();
    binder::ParcelWriter writer(parcel);
    writer.WriteU32(0); // AIDL no-exception marker.
    const uint64_t object_position = writer.WriteBinderHandle(client_handle);
    metadata.data_size = parcel.size();
    metadata.offsets_size = sizeof(uint64_t);
    while (parcel.size() % alignof(uint64_t)) parcel.push_back(std::byte{0});
    metadata.offsets_offset = parcel.size();
    writer.WriteU64(object_position);
    return true;
}

bool BinderBrokerState::CreateSurfaceComposerLayer(uint32_t caller_pid,
    uint32_t client_handle, std::string_view name, std::vector<std::byte>& parcel,
    BuiltinReplyMetadata& metadata) {
    const auto client = surface_composer_clients.find(caller_pid);
    if (!caller_pid || client == surface_composer_clients.end() ||
        handle_for(caller_pid, client->second) != client_handle ||
        next_node_id == UINT64_MAX || next_surface_layer_id == 0 ||
        next_surface_layer_id > static_cast<uint32_t>(INT32_MAX) || name.empty() ||
        name.size() > 1024)
        return false;

    const int utf16_size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        name.data(), static_cast<int>(name.size()), nullptr, 0);
    if (utf16_size <= 0) return false;
    std::wstring converted_name(static_cast<size_t>(utf16_size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
            static_cast<int>(name.size()), converted_name.data(), utf16_size) != utf16_size)
        return false;

    BinderServiceNode layer{};
    layer.id = next_node_id++;
    layer.owner_pid = caller_pid;
    layer.builtin_reply = &ReplyBuiltinService<binder::BuiltinSurfaceLayer>;
    const uint32_t layer_id = next_surface_layer_id++;
    const uint32_t layer_handle = handle_for(caller_pid, layer.id);
    nodes.emplace(layer.id, std::move(layer));

    parcel.clear();
    binder::ParcelWriter writer(parcel);
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(1); // Non-null CreateSurfaceResult parcelable.
    const size_t parcelable_start = parcel.size();
    writer.WriteU32(0); // Generated CreateSurfaceResult parcelable size.
    const uint64_t object_position = writer.WriteBinderHandle(layer_handle);
    writer.WriteU32(layer_id);
    writer.WriteString16(std::u16string_view(
        reinterpret_cast<const char16_t*>(converted_name.data()), converted_name.size()));
    writer.WriteU32(0); // transformHint
    const auto parcelable_size = static_cast<uint32_t>(parcel.size() - parcelable_start);
    std::memcpy(parcel.data() + parcelable_start, &parcelable_size,
                sizeof(parcelable_size));

    metadata.data_size = parcel.size();
    metadata.offsets_size = sizeof(uint64_t);
    while (parcel.size() % alignof(uint64_t)) parcel.push_back(std::byte{0});
    metadata.offsets_offset = parcel.size();
    append_u64(parcel, object_position);
    return true;
}

std::optional<DesktopTaskSnapshot> BinderBrokerState::CreateDesktopTask(
    uint32_t caller_pid, const std::string& package_name,
    const std::string& activity_component) {
    if (!caller_pid) return std::nullopt;
    DesktopTaskSpec spec{};
    spec.client_id = caller_pid;
    spec.display_id = 0;
    spec.user_id = 0;
    spec.package_name = package_name;
    spec.task_affinity = package_name;
    spec.activity_component = activity_component;
    // Manifest launchMode/taskAffinity/supportsMultipleInstances are not
    // available to the broker parcel yet; defaults keep one task per launch
    // (Standard) with multiple instances allowed until Task 7 reads package
    // metadata authoritatively.
    spec.launch_mode = DesktopLaunchMode::Standard;
    spec.supports_multiple_instances = true;
    spec.windowing_mode = DesktopWindowingMode::Fullscreen;
    const auto [width, height] = DesktopDisplaySize(0);
    spec.bounds = {0, 0, static_cast<int32_t>(width),
                   static_cast<int32_t>(height)};
    return desktop_state.CreateTask(spec);
}

bool BinderBrokerState::FocusDesktopTask(uint32_t task_id) {
    const auto task = desktop_state.FindTask(task_id);
    if (!task) return false;
    return desktop_state.SetFocusedTask(task_id, task->generation);
}

bool BinderBrokerState::CloseDesktopTask(uint32_t task_id) {
    const auto task = desktop_state.FindTask(task_id);
    if (!task) return false;
    return desktop_state.RemoveTask(task_id, task->generation);
}

bool BinderBrokerState::ResizeDesktopTask(uint32_t task_id, DesktopBounds bounds,
                                          DesktopWindowingMode mode,
                                          int32_t resize_mode) {
    static_cast<void>(resize_mode); // All modes apply the requested bounds.
    const auto task = desktop_state.FindTask(task_id);
    if (!task) return false;
    return desktop_state.UpdateWindow(task_id, task->generation, mode, bounds);
}

bool BinderBrokerState::SetDesktopTaskResizable(uint32_t task_id,
                                                int32_t resizeable_mode) {
    static_cast<void>(resizeable_mode);
    const auto task = desktop_state.FindTask(task_id);
    if (!task) return false;
    desktop_task_resizeable_modes[task_id] = resizeable_mode;
    return desktop_state.UpdateWindow(
        task_id, task->generation,
        resizeable_mode == 0 ? DesktopWindowingMode::Fullscreen
                             : DesktopWindowingMode::Freeform,
        task->bounds);
}

std::vector<DesktopTaskSnapshot> BinderBrokerState::ListDesktopTasks(
    uint32_t display_id) {
    // Display.INVALID_DISPLAY (-1) means every display is in scope.
    if (display_id == UINT32_MAX) return desktop_state.Snapshot(std::nullopt);
    return desktop_state.Snapshot(display_id);
}

std::pair<uint32_t, uint32_t> BinderBrokerState::DesktopDisplaySize(
    uint32_t display_id) {
    static_cast<void>(display_id);
    return {static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CXSCREEN))),
            static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CYSCREEN)))};
}

int32_t BinderBrokerState::GetDesktopWindowingMode(uint32_t display_id) {
    static_cast<void>(display_id);
    return desktop_windowing_mode;
}

bool BinderBrokerState::SetDesktopWindowingMode(uint32_t display_id,
                                                int32_t windowing_mode) {
    static_cast<void>(display_id);
    // WindowConfiguration: UNDEFINED=0, FULLSCREEN=1, PINNED=2,
    // FREEFORM=5, MULTI_WINDOW=6.
    if (windowing_mode != 1 && windowing_mode != 2 && windowing_mode != 5 &&
        windowing_mode != 6) {
        return false;
    }
    desktop_windowing_mode = windowing_mode;
    return true;
}

std::optional<DesktopTaskSnapshot> BinderBrokerState::FindDesktopTaskForClient(
    uint32_t caller_pid) {
    if (!caller_pid) return std::nullopt;
    const auto tasks = desktop_state.Snapshot(0);
    for (auto iterator = tasks.rbegin(); iterator != tasks.rend(); ++iterator) {
        if (iterator->client_id == caller_pid) return *iterator;
    }
    return std::nullopt;
}

bool read_string16(std::span<const std::byte> parcel, size_t& cursor,
                   std::u16string& value) {
    if (cursor > parcel.size() || parcel.size() - cursor < sizeof(uint32_t)) return false;
    int32_t length{};
    std::memcpy(&length, parcel.data() + cursor, sizeof(length));
    cursor += sizeof(length);
    if (length < 0 || length > 1024) return false;
    const size_t byte_count = static_cast<size_t>(length) * sizeof(char16_t);
    if (byte_count > parcel.size() - cursor || parcel.size() - cursor - byte_count < sizeof(char16_t))
        return false;
    value.resize(static_cast<size_t>(length));
    if (byte_count) std::memcpy(value.data(), parcel.data() + cursor, byte_count);
    cursor += byte_count;
    char16_t terminator{};
    std::memcpy(&terminator, parcel.data() + cursor, sizeof(terminator));
    if (terminator != 0) return false;
    cursor += sizeof(terminator);
    cursor = (cursor + 3) & ~size_t{3};
    return cursor <= parcel.size();
}

bool translate_binder_objects(BinderBrokerState& state, uint32_t source_pid,
                              uint32_t destination_pid,
                              std::span<const std::byte> request,
                              const BinderTransactionData64& transaction,
                              std::vector<std::byte>& data,
                              std::vector<std::byte>& offsets) {
    if (transaction.data_size > request.size() || transaction.offsets_size > request.size() ||
        transaction.data_size > SIZE_MAX || transaction.offsets_size > SIZE_MAX ||
        transaction.offsets_size % sizeof(uint64_t) != 0 ||
        transaction.buffer > request.size() ||
        transaction.data_size > request.size() - transaction.buffer ||
        transaction.offsets > request.size() ||
        transaction.offsets_size > request.size() - transaction.offsets)
        return false;

    data.assign(request.begin() + static_cast<ptrdiff_t>(transaction.buffer),
                request.begin() + static_cast<ptrdiff_t>(transaction.buffer + transaction.data_size));
    offsets.assign(request.begin() + static_cast<ptrdiff_t>(transaction.offsets),
                   request.begin() + static_cast<ptrdiff_t>(transaction.offsets + transaction.offsets_size));
    for (size_t index = 0; index < offsets.size(); index += sizeof(uint64_t)) {
        uint64_t position{};
        std::memcpy(&position, offsets.data() + index, sizeof(position));
        if (position % alignof(uint32_t) != 0 || position > data.size() ||
            data.size() - position < sizeof(uint32_t) + 20)
            return false;
        auto* object = data.data() + static_cast<size_t>(position);
        const uint32_t original_type = load_u32(object);
        const uint32_t flags = load_u32(object + 4);
        uint64_t value{};
        uint64_t cookie{};
        std::memcpy(&value, object + 8, sizeof(value));
        std::memcpy(&cookie, object + 16, sizeof(cookie));

        const bool weak = original_type == binder::kernel::weak_binder_object_type ||
                          original_type == binder::kernel::weak_handle_object_type;
        const bool local = original_type == binder::kernel::binder_object_type ||
                           original_type == binder::kernel::weak_binder_object_type;
        if (!local && original_type != binder::kernel::handle_object_type &&
            original_type != binder::kernel::weak_handle_object_type)
            return false;
        if (local && value == 0 && cookie == 0) continue;
        if (!local && value > UINT32_MAX) return false;

        const BinderServiceNode* node = local
            ? state.local_node(source_pid, value, cookie, flags)
            : state.resolve_handle(source_pid, static_cast<uint32_t>(value));
        if (!node) return false;

        const bool delivered_local = node->owner_pid == destination_pid;
        const uint32_t translated_type = delivered_local
            ? (weak ? binder::kernel::weak_binder_object_type : binder::kernel::binder_object_type)
            : (weak ? binder::kernel::weak_handle_object_type : binder::kernel::handle_object_type);
        const uint32_t translated_flags = delivered_local ? node->flags : 0;
        const uint64_t translated_value = delivered_local
            ? node->binder : state.handle_for(destination_pid, node->id);
        const uint64_t translated_cookie = delivered_local ? node->cookie : 0;
        std::memcpy(object, &translated_type, sizeof(translated_type));
        std::memcpy(object + 4, &translated_flags, sizeof(translated_flags));
        std::memcpy(object + 8, &translated_value, sizeof(translated_value));
        std::memcpy(object + 16, &translated_cookie, sizeof(translated_cookie));
    }
    return true;
}

std::vector<std::byte> binder_write_read_reply(std::span<const std::byte> request,
                                               uint32_t caller_pid,
                                               uint32_t caller_thread_id,
                                               bool& deferred,
                                               BinderBrokerState& state) {
    using namespace winand::ipc;
    BinderTransportReply reply{binder_transport_magic, binder_transport_version,
        binder_transport_write_read, 0, 0, 0, 0, 0};
    std::vector<std::byte> commands;
    std::vector<std::byte> payload_data;
    std::vector<std::byte> ancillary_data;
    deferred = false;
    if (request.size() < sizeof(BinderTransportRequest)) {
        reply.status = 22;
    } else {
        BinderTransportRequest header{};
        std::memcpy(&header, request.data(), sizeof(header));
        if (header.magic != binder_transport_magic || header.version != binder_transport_version ||
            header.operation != binder_transport_write_read ||
            header.write_bytes > binder_transport_max_buffer ||
            header.read_capacity > binder_transport_max_buffer ||
            request.size() < sizeof(header) + header.write_bytes) {
            reply.status = 22;
        } else {
            size_t cursor = sizeof(header);
            const size_t end = sizeof(header) + header.write_bytes;
            size_t parcel_cursor = end;
            while (cursor < end && reply.status == 0) {
                if (end - cursor < sizeof(uint32_t)) { reply.status = 22; break; }
                const uint32_t command = load_u32(request.data() + cursor);
                cursor += sizeof(uint32_t);
                enum class Effect { none, transaction, reply } effect = Effect::none;
                if (!binder::kernel::IsWriteCommand(command)) {
                    reply.status = 25; // ENOTTY: unknown Binder command
                }
                if (command == binder::kernel::bc_transaction) effect = Effect::transaction;
                if (command == binder::kernel::bc_reply) effect = Effect::reply;
                const size_t payload = binder::kernel::PayloadSize(command);
                if (payload > end - cursor) { reply.status = 22; break; }
                const std::byte* command_payload = request.data() + cursor;
                cursor += payload;
                BinderTransactionData64 transaction{};
                if (effect == Effect::transaction || effect == Effect::reply) {
                    std::memcpy(&transaction, command_payload, sizeof(transaction));
                    const auto consume = [&](uint64_t offset, uint64_t length) {
                        if (!length) return offset == 0;
                        if (offset != parcel_cursor || length > request.size() - parcel_cursor)
                            return false;
                        parcel_cursor += static_cast<size_t>(length);
                        return true;
                    };
                    if (!consume(transaction.buffer, transaction.data_size) ||
                        transaction.offsets_size % sizeof(uint64_t) != 0 ||
                        !consume(transaction.offsets, transaction.offsets_size)) {
                        reply.status = 22;
                        break;
                    }
                    // Validate object positions before a transaction handler
                    // can interpret anything in the Parcel as a Binder object.
                    uint64_t previous_end = 0;
                    constexpr uint64_t minimum_object_size =
                        sizeof(binder::kernel::FlatBinderObject64);
                    for (uint64_t index = 0; index < transaction.offsets_size;
                         index += sizeof(uint64_t)) {
                        uint64_t position{};
                        std::memcpy(&position, request.data() + transaction.offsets + index,
                                    sizeof(position));
                        if (position % alignof(uint32_t) != 0 || position < previous_end ||
                            position > transaction.data_size ||
                            transaction.data_size - position < minimum_object_size) {
                            reply.status = 22;
                            break;
                        }
                        previous_end = position + minimum_object_size;
                    }
                    if (reply.status != 0) break;
                }
                if (effect == Effect::transaction) {
                    append_u32(commands, binder::kernel::br_transaction_complete);
                    const uint32_t target_handle = load_u32(command_payload);
                    const uint32_t transaction_code = load_u32(command_payload + 16);
                    const uint32_t flags = load_u32(command_payload + 20);
                    constexpr uint32_t one_way = 1;
                    const bool ping = target_handle == 0 &&
                                      transaction_code == binder::ping_transaction;
                    bool builtin_ping = false;
                    uint64_t data_size = 0;
                    uint64_t offsets_size = 0;
                    uint64_t payload_offset = 0;
                    uint64_t offsets_offset = 0;
                    if (target_handle == 0 &&
                        transaction_code == binder::interface_transaction) {
                        // IBinder::getInterfaceDescriptor reads a String16 directly.
                        constexpr std::u16string_view descriptor = u"android.os.IServiceManager";
                        append_u32(payload_data, static_cast<uint32_t>(descriptor.size()));
                        const auto* bytes = reinterpret_cast<const std::byte*>(descriptor.data());
                        payload_data.insert(payload_data.end(), bytes, bytes + descriptor.size() * sizeof(char16_t));
                        payload_data.resize((payload_data.size() + sizeof(char16_t) + 3) & ~size_t{3});
                        data_size = payload_data.size();
                    } else if (target_handle == 0 && transaction_code >= 1 && transaction_code <= 9) {
                        const auto data_begin = static_cast<size_t>(transaction.buffer);
                        const auto parcel = request.subspan(data_begin,
                            static_cast<size_t>(transaction.data_size));
                        size_t parcel_cursor = 0;
                        if (parcel.size() < 3 * sizeof(uint32_t)) {
                            reply.status = 22;
                            break;
                        }
                        uint32_t strict_mode{}, work_source{}, binder_header{};
                        std::memcpy(&strict_mode, parcel.data(), sizeof(strict_mode));
                        std::memcpy(&work_source, parcel.data() + sizeof(strict_mode), sizeof(work_source));
                        std::memcpy(&binder_header, parcel.data() + 2 * sizeof(uint32_t), sizeof(binder_header));
                        if (binder_header != binder::kernel::system_interface_token) {
                            reply.status = 22;
                            break;
                        }
                        parcel_cursor = 3 * sizeof(uint32_t);
                        std::u16string token;
                        std::u16string service_name;
                        if (!read_string16(parcel, parcel_cursor, token) ||
                            token != u"android.os.IServiceManager") {
                            reply.status = 22;
                            break;
                        }
                        static_cast<void>(strict_mode);
                        static_cast<void>(work_source);
                        if (transaction_code == 6) {
                            if (parcel.size() - parcel_cursor < sizeof(uint32_t)) {
                                reply.status = 22;
                                break;
                            }
                            const size_t service_count = state.services.size();
                            if (service_count > UINT32_MAX) {
                                reply.status = 75;
                                break;
                            }
                            append_u32(payload_data, 0); // AIDL no-exception marker
                            append_u32(payload_data, static_cast<uint32_t>(service_count));
                            for (const auto& [name, service] : state.services) {
                                static_cast<void>(service);
                                append_string16(payload_data, name);
                            }
                            data_size = payload_data.size();
                        } else if (!read_string16(parcel, parcel_cursor, service_name) ||
                                   service_name.empty()) {
                            reply.status = 22;
                            break;
                        } else if (transaction_code == 7 || transaction_code == 8) {
                            if (transaction.offsets_size != sizeof(uint64_t) ||
                                parcel_cursor > transaction.data_size ||
                                transaction.data_size - parcel_cursor <
                                    sizeof(binder::kernel::FlatBinderObject64) + sizeof(uint32_t)) {
                                reply.status = 22;
                                break;
                            }
                            uint64_t object_position{};
                            std::memcpy(&object_position, request.data() + transaction.offsets,
                                        sizeof(object_position));
                            if (object_position != parcel_cursor ||
                                object_position > transaction.data_size -
                                    sizeof(binder::kernel::FlatBinderObject64) - sizeof(uint32_t)) {
                                reply.status = 22;
                                break;
                            }
                            const auto* object = parcel.data() + object_position;
                            const uint32_t type = load_u32(object);
                            uint64_t value{}, cookie{};
                            std::memcpy(&value, object + 8, sizeof(value));
                            std::memcpy(&cookie, object + 16, sizeof(cookie));
                            const BinderServiceNode* callback = nullptr;
                            if (type == binder::kernel::binder_object_type) {
                                callback = state.local_node(caller_pid, value, cookie,
                                    load_u32(object + 4), load_u32(object + 24));
                            } else if (type == binder::kernel::handle_object_type &&
                                       value <= UINT32_MAX) {
                                callback = state.resolve_handle(caller_pid,
                                    static_cast<uint32_t>(value));
                            }
                            if (!callback) {
                                reply.status = 22;
                                break;
                            }
                            const uint64_t callback_node_id = callback->id;
                            auto& registrations = state.notifications[service_name];
                            if (transaction_code == 7) {
                                const auto duplicate = std::find_if(registrations.begin(),
                                    registrations.end(), [&](const auto& registration) {
                                        return registration.pid == caller_pid &&
                                            registration.callback_node_id == callback_node_id;
                                    });
                                if (duplicate == registrations.end()) {
                                    registrations.push_back({caller_pid, callback_node_id});
                                }
                                if (const auto found = state.services.find(service_name);
                                    found != state.services.end()) {
                                    state.notify_service(found->first, found->second);
                                } else if (const auto builtin =
                                               BuiltinServiceRegistry::Find(service_name)) {
                                    state.register_builtin_service(service_name, *builtin);
                                }
                            } else {
                                std::erase_if(registrations, [&](const auto& registration) {
                                    return registration.pid == caller_pid &&
                                        registration.callback_node_id == callback_node_id;
                                });
                                if (registrations.empty())
                                    state.notifications.erase(service_name);
                            }
                            append_u32(payload_data, 0); // AIDL no-exception marker.
                            data_size = sizeof(uint32_t);
                        } else if (transaction_code == 9) {
                            const bool declared = state.services.contains(service_name) ||
                                BuiltinServiceRegistry::Find(service_name).has_value();
                            append_u32(payload_data, 0); // AIDL no-exception marker.
                            append_u32(payload_data, declared ? 1u : 0u);
                            data_size = 2 * sizeof(uint32_t);
                        } else if (transaction_code == 5) {
                            if (transaction.offsets_size != sizeof(uint64_t) ||
                                transaction.data_size - parcel_cursor < 24 + 12) {
                                reply.status = 22;
                                break;
                            }
                            uint64_t object_position{};
                            std::memcpy(&object_position, request.data() + transaction.offsets,
                                        sizeof(object_position));
                            if (object_position != parcel_cursor ||
                                object_position > transaction.data_size - 24 - 4) {
                                reply.status = 22;
                                break;
                            }
                            const auto* object = parcel.data() + object_position;
                            const uint32_t type = load_u32(object);
                            if (type != binder::kernel::binder_object_type) {
                                reply.status = 22;
                                break;
                            }
                            uint64_t binder{}, cookie{};
                            std::memcpy(&binder, object + 8, sizeof(binder));
                            std::memcpy(&cookie, object + 16, sizeof(cookie));
                            const uint32_t stability = load_u32(object + 24);
                            const auto* node = state.local_node(caller_pid, binder, cookie,
                                                                load_u32(object + 4), stability);
                            if (!node) {
                                reply.status = 22;
                                break;
                            }
                            const auto [service, inserted] = state.services.insert_or_assign(
                                std::move(service_name), *node);
                            static_cast<void>(inserted);
                            state.notify_service(service->first, service->second);
                            append_u32(payload_data, 0); // AIDL no-exception result
                            data_size = sizeof(uint32_t);
                        } else {
                            if (const auto builtin = BuiltinServiceRegistry::Find(service_name))
                                state.register_builtin_service(service_name, *builtin);
                            const auto found = state.services.find(service_name);
                            if (found != state.services.end()) {
                                const auto& service = found->second;
                                const bool modern = transaction_code == 2 || transaction_code == 4;
                                const uint64_t object_position = modern ? 20 : 4;
                                const uint32_t object_type = service.owner_pid == caller_pid
                                    ? binder::kernel::binder_object_type
                                    : binder::kernel::handle_object_type;
                                if (modern) {
                                    append_u32(payload_data, 0);  // AIDL no-exception marker
                                    append_u32(payload_data, 1);  // Service typed object present
                                    append_u32(payload_data, 0);  // Service union: serviceWithMetadata
                                    append_u32(payload_data, 1);  // serviceWithMetadata present
                                    append_u32(payload_data, 36); // parcelable size, including Binder stability.
                                } else {
                                    append_u32(payload_data, 0); // AIDL no-exception marker
                                }
                                append_u32(payload_data, object_type);
                                append_u32(payload_data, service.flags);
                                append_u64(payload_data, service.owner_pid == caller_pid
                                    ? service.binder : state.handle_for(caller_pid, service.id));
                                append_u64(payload_data, service.owner_pid == caller_pid ? service.cookie : 0);
                                append_u32(payload_data, service.stability);
                                if (modern) {
                                    append_u32(payload_data, 0); // isLazyService
                                    data_size = 52;
                                } else {
                                    data_size = 32;
                                }
                                offsets_size = sizeof(uint64_t);
                                offsets_offset = payload_data.size();
                                append_u64(payload_data, object_position);
                            } else if (transaction_code == 2 || transaction_code == 4) {
                        // Android 17 IServiceManager.getService2/checkService2:
                        // return ServiceWithMetadata(null, false), represented
                        // as a null flat Binder object without an offset entry.
                        binder::ParcelWriter writer(payload_data);
                        writer.WriteU32(0); // AIDL no-exception marker.
                        writer.WriteU32(1); // Non-null Service typed object.
                        writer.WriteU32(0); // Service union: serviceWithMetadata.
                        writer.WriteU32(1); // Non-null ServiceWithMetadata.
                        const size_t parcelable_start = payload_data.size();
                        writer.WriteU32(0); // Generated parcelable size.
                        const uint64_t object_offset = writer.WriteNullBinder();
                        writer.WriteU32(0); // isLazyService=false.
                        const auto parcelable_size = static_cast<uint32_t>(
                            payload_data.size() - parcelable_start);
                        std::memcpy(payload_data.data() + parcelable_start,
                            &parcelable_size, sizeof(parcelable_size));
                        data_size = payload_data.size();
                        offsets_size = sizeof(uint64_t);
                        offsets_offset = payload_data.size();
                        writer.WriteU64(object_offset);
                            } else {
                        // Legacy getService/checkService return a nullable
                        // strong Binder directly.
                        binder::ParcelWriter writer(payload_data);
                        writer.WriteU32(0); // AIDL no-exception marker.
                        const uint64_t object_offset = writer.WriteNullBinder();
                        data_size = payload_data.size();
                        offsets_size = sizeof(uint64_t);
                        offsets_offset = payload_data.size();
                        writer.WriteU64(object_offset);
                            }
                        }
                    } else if (target_handle != 0) {
                        const auto* target = state.resolve_handle(caller_pid, target_handle);
                        if (!target) {
#if !defined(NDEBUG)
                            std::fprintf(stderr,
                                "[WinAnd Binder] dead reply: unresolved handle=%u code=0x%08x pid=%u\n",
                                target_handle, transaction_code, caller_pid);
                            std::fflush(stderr);
#endif
                            append_u32(commands, binder::kernel::br_dead_reply);
                        } else if (target->builtin_reply) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            const uint32_t related_handle = target->related_node_id
                                ? state.handle_for(caller_pid, target->related_node_id) : 0;
                            BuiltinReplyMetadata metadata{};
                            if (target->builtin_reply(state, caller_pid, transaction_code,
                                    parcel, payload_data, related_handle, metadata)) {
                                data_size = metadata.data_size;
                                offsets_size = metadata.offsets_size;
                                offsets_offset = metadata.offsets_offset;
                                if (!metadata.ancillary.empty()) {
                                    if (!ancillary_data.empty()) {
                                        reply.status = 95;
                                        break;
                                    }
                                    ancillary_data = std::move(metadata.ancillary);
                                }
                                builtin_ping = transaction_code == binder::ping_transaction;
                            } else {
#if !defined(NDEBUG)
                                std::fprintf(stderr,
                                    "[WinAnd Binder] failed reply: builtin handle=%u node=%llu code=0x%08x pid=%u data=%llu\n",
                                    target_handle, static_cast<unsigned long long>(target->id),
                                    transaction_code, caller_pid,
                                    static_cast<unsigned long long>(transaction.data_size));
                                std::fflush(stderr);
#endif
                                append_u32(commands, binder::kernel::br_failed_reply);
                            }
                        } else {
                            BinderDelivery delivery{};
                            delivery.command = binder::kernel::br_transaction;
                            delivery.transaction = transaction;
                            const uint64_t target_pointer = target->binder;
                            std::memcpy(&delivery.transaction.target_handle, &target_pointer,
                                        sizeof(target_pointer));
                            delivery.transaction.cookie = target->cookie;
                            delivery.transaction.sender_pid = caller_pid;
                            delivery.transaction.sender_euid = 0;
                            delivery.transaction.buffer = 0;
                            delivery.transaction.offsets = transaction.data_size;
                            delivery.transaction_id = (flags & one_way) ? 0 : state.next_transaction_id++;
                            delivery.sender_thread_id = caller_thread_id;
                            std::vector<std::byte> translated_data;
                            std::vector<std::byte> translated_offsets;
                            if (!translate_binder_objects(state, caller_pid, target->owner_pid,
                                    request, transaction, translated_data, translated_offsets)) {
                                reply.status = 95;
                                break;
                            }
                            delivery.transaction.data_size = translated_data.size();
                            delivery.transaction.offsets_size = translated_offsets.size();
                            delivery.transaction.offsets = translated_offsets.empty()
                                ? 0 : translated_data.size();
                            delivery.payload = std::move(translated_data);
                            delivery.payload.insert(delivery.payload.end(), translated_offsets.begin(),
                                                    translated_offsets.end());
                            if (delivery.transaction_id) {
                                delivery.transaction.sender_pid = caller_pid;
                            }
                            state.enqueue(std::move(delivery), target->owner_pid);
                        }
                    } else if (!ping) {
                        append_u32(commands, binder::kernel::br_dead_reply);
                    }
                    if (flags & one_way) {
                        payload_data.clear();
                        data_size = 0;
                        offsets_size = 0;
                        offsets_offset = 0;
                    }
                    // A synchronous libbinder call waits for a reply even
                    // when the caller supplied no Parcel to receive it.
                    if ((flags & one_way) == 0 && (data_size != 0 || ping || builtin_ping)) {
                        append_u32(commands, binder::kernel::br_reply);
                        BinderTransactionData64 transaction_reply{};
                        transaction_reply.code = transaction_code;
                        transaction_reply.sender_pid = GetCurrentProcessId();
                        transaction_reply.data_size = data_size;
                        transaction_reply.offsets_size = offsets_size;
                        transaction_reply.buffer = payload_offset;
                        transaction_reply.offsets = offsets_offset;
                        const auto* bytes = reinterpret_cast<const std::byte*>(&transaction_reply);
                        commands.insert(commands.end(), bytes, bytes + sizeof(transaction_reply));
                    }
                } else if (effect == Effect::reply) {
                    append_u32(commands, binder::kernel::br_transaction_complete);
                    const auto key = std::pair{caller_pid, caller_thread_id};
                    const auto pending = state.pending_calls.find(key);
                    if (pending == state.pending_calls.end() || pending->second.empty()) {
                        append_u32(commands, binder::kernel::br_failed_reply);
                    } else {
                        const BinderPendingCall call = pending->second.back();
                        BinderDelivery delivery{};
                        delivery.command = binder::kernel::br_reply;
                        delivery.transaction.code = call.code;
                        delivery.transaction.sender_pid = caller_pid;
                        delivery.transaction.sender_euid = 0;
                        delivery.transaction.buffer = 0;
                        std::vector<std::byte> translated_data;
                        std::vector<std::byte> translated_offsets;
                        if (!translate_binder_objects(state, caller_pid, call.caller_pid,
                                request, transaction, translated_data, translated_offsets)) {
                            reply.status = 95;
                            break;
                        }
                        pending->second.pop_back();
                        if (pending->second.empty()) state.pending_calls.erase(pending);
                        delivery.transaction.data_size = translated_data.size();
                        delivery.transaction.offsets_size = translated_offsets.size();
                        delivery.transaction.offsets = translated_offsets.empty()
                            ? 0 : translated_data.size();
                        delivery.payload = std::move(translated_data);
                        delivery.payload.insert(delivery.payload.end(), translated_offsets.begin(),
                                                translated_offsets.end());
                        state.enqueue(std::move(delivery), call.caller_pid);
                    }
                } else if (command == binder::kernel::bc_request_death_notification) {
                    const uint32_t handle = load_u32(command_payload);
                    uint64_t cookie{};
                    std::memcpy(&cookie, command_payload + sizeof(handle), sizeof(cookie));
                    const auto* node = state.resolve_handle(caller_pid, handle);
                    if (!node) {
                        append_u32(commands, binder::kernel::br_failed_reply);
                    } else {
                        state.death_notifications.insert_or_assign({caller_pid, handle},
                            BinderDeathRegistration{node->id, cookie});
                    }
                } else if (command == binder::kernel::bc_clear_death_notification) {
                    const uint32_t handle = load_u32(command_payload);
                    uint64_t cookie{};
                    std::memcpy(&cookie, command_payload + sizeof(handle), sizeof(cookie));
                    const auto found = state.death_notifications.find({caller_pid, handle});
                    if (found != state.death_notifications.end()) {
                        cookie = found->second.cookie;
                        state.death_notifications.erase(found);
                    }
                    BinderDelivery delivery{};
                    delivery.command = binder::kernel::br_clear_death_notification_done;
                    delivery.command_value = cookie;
                    state.enqueue(std::move(delivery), caller_pid);
                    if (commands.empty()) {
                        append_u32(commands, binder::kernel::br_transaction_complete);
                    }
                }
            }
            if (reply.status == 0 && cursor == end && parcel_cursor == request.size()) {
                reply.write_consumed = header.write_bytes;
                if (commands.empty() && header.read_capacity >= sizeof(uint32_t)) {
                    auto delivery = state.take_delivery(caller_pid);
                    if (delivery) {
                        const size_t record_size = sizeof(uint32_t) +
                            binder::kernel::PayloadSize(delivery->command);
                        if (record_size > header.read_capacity) {
                            state.requeue(std::move(*delivery), caller_pid);
                            reply.status = 105;
                        } else {
                            append_u32(commands, delivery->command);
                            if (binder::kernel::PayloadSize(delivery->command) == sizeof(uint64_t)) {
                                append_u64(commands, delivery->command_value);
                            } else if (binder::kernel::PayloadSize(delivery->command) ==
                                       sizeof(BinderTransactionData64)) {
                                const auto* bytes = reinterpret_cast<const std::byte*>(&delivery->transaction);
                                commands.insert(commands.end(), bytes, bytes + sizeof(delivery->transaction));
                            }
                            payload_data = std::move(delivery->payload);
                            if (delivery->transaction_id) {
                                const uint32_t sender_pid = delivery->transaction.sender_pid;
                                const uint32_t sender_thread_id = delivery->sender_thread_id;
                                const uint32_t flags = delivery->transaction.flags;
                                state.pending_calls[{caller_pid, caller_thread_id}].push_back(
                                    {sender_pid, sender_thread_id, delivery->transaction.code, flags,
                                     delivery->transaction_id});
                            }
                        }
                    } else if (header.write_bytes == 0) {
                        deferred = true;
                    } else {
                        append_u32(commands, binder::kernel::br_noop);
                    }
                }
                if (commands.size() > header.read_capacity) {
                    commands.clear();
                    payload_data.clear();
                    reply.status = 105; // ENOBUFS
                }
            } else if (reply.status == 0) {
                reply.status = 22;
            }
        }
    }
    if (reply.status != 0) {
        commands.clear();
        payload_data.clear();
        ancillary_data.clear();
        reply.write_consumed = 0;
    }
    reply.read_bytes = static_cast<uint32_t>(commands.size());
    reply.payload_bytes = static_cast<uint32_t>(payload_data.size());
    reply.ancillary_bytes = static_cast<uint32_t>(ancillary_data.size());
    std::vector<std::byte> result(sizeof(reply));
    std::memcpy(result.data(), &reply, sizeof(reply));
    result.insert(result.end(), commands.begin(), commands.end());
    result.insert(result.end(), payload_data.begin(), payload_data.end());
    result.insert(result.end(), ancillary_data.begin(), ancillary_data.end());
    return result;
}

[[noreturn]] void fail(const char* operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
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

std::wstring quote(std::wstring_view text) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t ch : text) {
        if (ch == L'\\') { ++slashes; continue; }
        if (ch == L'\"') {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(ch);
            slashes = 0;
            continue;
        }
        result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(ch);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

} // namespace

BrokerLease::BrokerLease(HANDLE section, void* view, HANDLE ready_event, HANDLE process,
                         DWORD process_id, uint32_t channel_slot, HANDLE channel_section,
                         void* channel_view, HANDLE request_event, HANDLE reply_event) noexcept
    : section_(section), view_(view), ready_event_(ready_event), process_(process),
      process_id_(process_id), channel_slot_(channel_slot), channel_section_(channel_section),
      channel_view_(channel_view), request_event_(request_event), reply_event_(reply_event) {}

BrokerLease::~BrokerLease() { Close(); }

BrokerLease::BrokerLease(BrokerLease&& other) noexcept
    : section_(std::exchange(other.section_, nullptr)),
      view_(std::exchange(other.view_, nullptr)),
      ready_event_(std::exchange(other.ready_event_, nullptr)),
      process_(std::exchange(other.process_, nullptr)),
      process_id_(std::exchange(other.process_id_, 0)),
      channel_slot_(std::exchange(other.channel_slot_, 0)),
      channel_section_(std::exchange(other.channel_section_, nullptr)),
      channel_view_(std::exchange(other.channel_view_, nullptr)),
      request_event_(std::exchange(other.request_event_, nullptr)),
      reply_event_(std::exchange(other.reply_event_, nullptr)),
      desktop_transport_(std::move(other.desktop_transport_)) {}

BrokerLease& BrokerLease::operator=(BrokerLease&& other) noexcept {
    if (this != &other) {
        Close();
        section_ = std::exchange(other.section_, nullptr);
        view_ = std::exchange(other.view_, nullptr);
        ready_event_ = std::exchange(other.ready_event_, nullptr);
        process_ = std::exchange(other.process_, nullptr);
        process_id_ = std::exchange(other.process_id_, 0);
        channel_slot_ = std::exchange(other.channel_slot_, 0);
        channel_section_ = std::exchange(other.channel_section_, nullptr);
        channel_view_ = std::exchange(other.channel_view_, nullptr);
        request_event_ = std::exchange(other.request_event_, nullptr);
        reply_event_ = std::exchange(other.reply_event_, nullptr);
        desktop_transport_ = std::move(other.desktop_transport_);
    }
    return *this;
}

void BrokerLease::Close() noexcept {
    desktop_transport_ = DesktopTransportClient{};
    if (channel_view_) {
        auto* channel = static_cast<BinderChannel*>(channel_view_);
        InterlockedExchange(&channel->status, 0);
        InterlockedExchange(&channel->request_length, 0);
        MemoryBarrier();
        channel->magic = 0;
        UnmapViewOfFile(channel_view_);
    }
    channel_view_ = nullptr;
    if (request_event_) CloseHandle(request_event_);
    request_event_ = nullptr;
    if (reply_event_) CloseHandle(reply_event_);
    reply_event_ = nullptr;
    if (channel_section_) CloseHandle(channel_section_);
    channel_section_ = nullptr;
    if (view_ && channel_slot_ < broker_slot_count) {
        auto* control = static_cast<BrokerControl*>(view_);
        InterlockedExchange(&control->slots[channel_slot_].owner_pid, 0);
        InterlockedExchange(&control->slots[channel_slot_].claimed, 0);
    }
    if (view_) UnmapViewOfFile(view_);
    view_ = nullptr;
    if (ready_event_) CloseHandle(ready_event_);
    ready_event_ = nullptr;
    if (process_) CloseHandle(process_);
    process_ = nullptr;
    if (section_) CloseHandle(section_);
    section_ = nullptr;
    process_id_ = 0;
    channel_slot_ = 0;
}

std::vector<std::byte> BrokerLease::Exchange(std::span<const std::byte> request) const {
    if (!view_ || !channel_view_ || !request_event_ || !reply_event_ || request.empty() ||
        request.size() > channel_capacity) {
        throw std::invalid_argument("Invalid or oversized WinAndSys broker request");
    }
    auto* channel = static_cast<BinderChannel*>(channel_view_);
    auto* control = static_cast<BrokerControl*>(view_);
    auto& slot = control->slots[channel_slot_];
    const ULONGLONG deadline = GetTickCount64() + broker_wait_ms;
    while (InterlockedCompareExchange(&slot.request_pending, 1, 0) != 0) {
        if (GetTickCount64() >= deadline) throw std::runtime_error("Broker request slot remained busy");
        Sleep(1);
    }
    struct SlotGuard {
        BrokerSlot& slot;
        ~SlotGuard() { InterlockedExchange(&slot.request_pending, 0); }
    } slot_guard{slot};

    const LONG sequence = InterlockedIncrement(&channel->request_sequence);
    channel->request_thread_id = GetCurrentThreadId();
    ResetEvent(reply_event_);
    InterlockedExchange(&channel->request_length, 0);
    InterlockedExchange(&slot.reply_ready, 0);
    std::memcpy(channel->request, request.data(), request.size());
    InterlockedExchange(&channel->request_length, static_cast<LONG>(request.size()));
    InterlockedExchange(&channel->reply_length, 0);
    MemoryBarrier();
    if (!SetEvent(request_event_)) fail("Signal broker request");

    const DWORD wait = WaitForSingleObject(reply_event_, broker_wait_ms);
    if (wait == WAIT_TIMEOUT) throw std::runtime_error("Timed out waiting for winandsys broker reply");
    if (wait == WAIT_FAILED) fail("Wait for broker reply");
    MemoryBarrier();
    const LONG length = channel->reply_length;
    if (channel->magic != channel_magic || channel->version != channel_version ||
        channel->capacity != channel_capacity || length < 0 ||
        static_cast<size_t>(length) > channel_capacity || channel->reply_sequence != sequence ||
        channel->status != 1)
        throw std::runtime_error("Broker returned an invalid Binder channel reply");
    return {channel->reply, channel->reply + length};
}

BrokerLease BrokerLease::Connect(const std::filesystem::path& runtime_directory,
                                 const std::filesystem::path& broker_executable) {
    const auto identity = ResolveRuntimeIdentity(runtime_directory);
    auto name_space = PrivateNamespace::OpenOrCreate(identity);
    static_cast<void>(RuntimeInfo::OpenOrCreate(name_space, identity));

    const std::wstring base = identity.alias_prefix + L"\\";
    const std::wstring section_name = base + L"BrokerControl";
    const std::wstring event_name = base + L"BrokerReady";
    SetLastError(ERROR_SUCCESS);
    Handle section(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, 4096, section_name.c_str()));
    if (!section.get()) fail("Create broker control section");
    const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
    View view(MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4096));
    if (!view.get()) fail("Map broker control section");

    Handle ready_event(CreateEventW(nullptr, TRUE, FALSE, event_name.c_str()));
    if (!ready_event.get()) fail("Create broker readiness event");

    auto attach = [&](DWORD pid, HANDLE process_handle) -> BrokerLease {
        Handle process_owner(process_handle);
        auto* control = static_cast<BrokerControl*>(view.get());
        size_t selected = broker_slot_count;
        for (size_t index = 0; index < broker_slot_count; ++index) {
            if (InterlockedCompareExchange(&control->slots[index].claimed, 1, 0) == 0) {
                selected = index;
                break;
            }
        }
        if (selected == broker_slot_count) throw std::runtime_error("winandsys broker client table is full");

        Handle channel_section(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
            0, static_cast<DWORD>(sizeof(BinderChannel)),
            slot_name(base, selected, L"").c_str()));
        if (!channel_section.get()) {
            InterlockedExchange(&control->slots[selected].claimed, 0);
            fail("Create Binder client section");
        }
        View channel_view(MapViewOfFile(channel_section.get(), FILE_MAP_READ | FILE_MAP_WRITE,
                                        0, 0, sizeof(BinderChannel)));
        if (!channel_view.get()) {
            InterlockedExchange(&control->slots[selected].claimed, 0);
            fail("Map Binder client section");
        }
        Handle request_event(CreateEventW(nullptr, FALSE, FALSE,
            slot_name(base, selected, L"Request").c_str()));
        Handle reply_event(CreateEventW(nullptr, TRUE, FALSE,
            slot_name(base, selected, L"Reply").c_str()));
        if (!request_event.get() || !reply_event.get()) {
            InterlockedExchange(&control->slots[selected].claimed, 0);
            fail("Create Binder client events");
        }

        auto* channel = static_cast<BinderChannel*>(channel_view.get());
        std::memset(channel, 0, sizeof(*channel));
        channel->version = channel_version;
        channel->capacity = static_cast<uint32_t>(channel_capacity);
        channel->owner_pid = GetCurrentProcessId();
        channel->magic = channel_magic;
        InterlockedExchange(&control->slots[selected].request_pending, 0);
        InterlockedExchange(&control->slots[selected].reply_ready, 0);
        const LONG generation = InterlockedIncrement(&control->slots[selected].generation);
        DesktopTransportClient desktop_transport;
        try {
            desktop_transport = DesktopTransportClient::Create(identity.alias_prefix,
                static_cast<uint32_t>(selected), static_cast<uint32_t>(generation),
                GetCurrentProcessId());
        } catch (...) {
            InterlockedExchange(&control->slots[selected].claimed, 0);
            throw;
        }
        InterlockedExchange(&control->slots[selected].owner_pid, static_cast<LONG>(GetCurrentProcessId()));
        MemoryBarrier();
        if (!SetEvent(request_event.get())) {
            InterlockedExchange(&control->slots[selected].owner_pid, 0);
            InterlockedExchange(&control->slots[selected].claimed, 0);
            fail("Notify broker of a new desktop channel");
        }
        if (control->state != broker_ready || control->process_id != static_cast<LONG>(pid)) {
            InterlockedExchange(&control->slots[selected].owner_pid, 0);
            InterlockedExchange(&control->slots[selected].claimed, 0);
            throw std::runtime_error("winandsys broker is stopping; retry attachment");
        }
        BrokerLease lease(section.release(), view.release(), ready_event.release(), process_owner.release(),
            pid, static_cast<uint32_t>(selected), channel_section.release(), channel_view.release(),
            request_event.release(), reply_event.release());
        lease.desktop_transport_ = std::move(desktop_transport);
        return lease;
    };

    auto start_broker = [&]() -> HANDLE {
        auto* mutable_control = static_cast<BrokerControl*>(view.get());
        ResetEvent(ready_event.get());
        InterlockedExchange(&mutable_control->state, broker_starting);
        mutable_control->version = broker_version;
        mutable_control->magic = broker_magic;
        MemoryBarrier();
        std::wstring command = quote(broker_executable.wstring()) + L" --runtime-dir " +
            quote(runtime_directory.wstring());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process_info{};
        if (!CreateProcessW(broker_executable.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr, runtime_directory.c_str(),
            &startup, &process_info)) {
            const DWORD error = GetLastError();
            InterlockedExchange(&static_cast<BrokerControl*>(view.get())->state, broker_failed);
            SetEvent(ready_event.get());
            fail("Start winandsys.exe", error);
        }
        CloseHandle(process_info.hThread);
        Handle process(process_info.hProcess);
        InterlockedExchange(&mutable_control->process_id, static_cast<LONG>(process_info.dwProcessId));
        const HANDLE wait_handles[] = {ready_event.get(), process.get()};
        const DWORD wait = WaitForMultipleObjects(2, wait_handles, FALSE, broker_wait_ms);
        if (wait == WAIT_OBJECT_0 + 1) {
            InterlockedExchange(&static_cast<BrokerControl*>(view.get())->state, broker_failed);
            SetEvent(ready_event.get());
            throw std::runtime_error("winandsys.exe exited before publishing readiness");
        }
        if (wait == WAIT_TIMEOUT) {
            TerminateProcess(process.get(), ERROR_TIMEOUT);
            InterlockedExchange(&static_cast<BrokerControl*>(view.get())->state, broker_failed);
            SetEvent(ready_event.get());
            throw std::runtime_error("winandsys.exe did not become ready before timeout");
        }
        if (wait == WAIT_FAILED) fail("Wait for winandsys.exe readiness");
        const auto* control = static_cast<const BrokerControl*>(view.get());
        if (control->magic != broker_magic || control->version != broker_version ||
            control->state != broker_ready || static_cast<DWORD>(control->process_id) != process_info.dwProcessId ||
            WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            throw std::runtime_error("winandsys.exe published an invalid readiness record");
        return process.release();
    };

    auto* control = static_cast<BrokerControl*>(view.get());
    const ULONGLONG deadline = GetTickCount64() + broker_wait_ms;
    for (;;) {
        MemoryBarrier();
        if (control->magic == broker_magic && control->version == broker_version &&
            control->state == broker_ready && control->process_id > 0) {
            const DWORD pid = static_cast<DWORD>(control->process_id);
            Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            if (process.get() && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) {
                try {
                    return attach(pid, process.release());
                } catch (const std::runtime_error&) {
                    // The broker may have atomically entered its idle shutdown
                    // while this client was claiming a channel. Re-evaluate it.
                }
            }
        }
        const LONG state = control->state;
        const DWORD pid = control->process_id > 0 ? static_cast<DWORD>(control->process_id) : 0;
        bool broker_alive = false;
        if (pid) {
            Handle process(OpenProcess(SYNCHRONIZE, FALSE, pid));
            broker_alive = process.get() && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
        }
        if (!broker_alive && (created || state == broker_failed || state == broker_stopping ||
                state == broker_ready || state == 0)) {
            if (InterlockedCompareExchange(&control->launcher_lock, 1, 0) == 0) {
                struct LauncherGuard {
                    BrokerControl& control;
                    ~LauncherGuard() { InterlockedExchange(&control.launcher_lock, 0); }
                } launcher_guard{*control};
                MemoryBarrier();
                const LONG locked_state = control->state;
                const DWORD locked_pid = control->process_id > 0
                    ? static_cast<DWORD>(control->process_id) : 0;
                bool locked_broker_alive = false;
                if (locked_pid) {
                    Handle process(OpenProcess(SYNCHRONIZE, FALSE, locked_pid));
                    locked_broker_alive = process.get() && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
                }
                if (!locked_broker_alive && (created || locked_state == broker_failed ||
                        locked_state == broker_stopping || locked_state == broker_ready || locked_state == 0)) {
                    Handle process(start_broker());
                    const DWORD launched_pid = control->process_id > 0
                        ? static_cast<DWORD>(control->process_id) : 0;
                    if (!launched_pid || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
                        throw std::runtime_error("winandsys.exe exited immediately after startup");
                    return attach(launched_pid, process.release());
                }
            }
        }
        if (GetTickCount64() >= deadline)
            throw std::runtime_error("Timed out waiting for winandsys.exe readiness");
        Sleep(1);
    }
}

int RunBroker(const std::filesystem::path& runtime_directory) {
    const auto identity = ResolveRuntimeIdentity(runtime_directory);
    auto name_space = PrivateNamespace::OpenOrCreate(identity);
    static_cast<void>(RuntimeInfo::OpenOrCreate(name_space, identity));
    const std::wstring base = identity.alias_prefix + L"\\";
    Handle section(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, 4096, (base + L"BrokerControl").c_str()));
    if (!section.get()) fail("Open broker control section");
    View view(MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4096));
    if (!view.get()) fail("Map broker control section");
    Handle ready_event(OpenEventW(EVENT_MODIFY_STATE, FALSE, (base + L"BrokerReady").c_str()));
    if (!ready_event.get()) fail("Open broker readiness event");

    auto* control = static_cast<BrokerControl*>(view.get());
    InterlockedExchange(&control->state, broker_starting);
    control->version = broker_version;
    control->process_id = static_cast<LONG>(GetCurrentProcessId());
    control->magic = broker_magic;
    MemoryBarrier();
    InterlockedExchange(&control->state, broker_ready);
    if (!SetEvent(ready_event.get())) fail("Signal broker readiness");

    std::array<HANDLE, broker_slot_count> requests{};
    std::array<HANDLE, broker_slot_count> idle_desktop_events{};
    for (size_t index = 0; index < requests.size(); ++index) {
        requests[index] = CreateEventW(nullptr, FALSE, FALSE,
            slot_name(base, index, L"Request").c_str());
        idle_desktop_events[index] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!requests[index] || !idle_desktop_events[index]) {
            for (HANDLE event : requests) if (event) CloseHandle(event);
            for (HANDLE event : idle_desktop_events) if (event) CloseHandle(event);
            fail("Create broker request event");
        }
    }

    RuntimeServices services(runtime_directory, identity.alias_prefix);
    BinderBrokerState binder_state;
    std::array<DesktopTransportServer, broker_slot_count> desktop_channels{};
    std::array<LONG, broker_slot_count> processed_sequences{};
    std::array<LONG, broker_slot_count> slot_generations{};
    std::array<LONG, broker_slot_count> slot_owners{};
    std::array<bool, broker_slot_count> deferred_reads{};
    std::array<bool, broker_slot_count> pending_desktop_events{};
    std::array<DesktopEventRecord, broker_slot_count> desktop_event_replies{};
    bool services_running = services.Refresh();
    ULONGLONG last_service_check = GetTickCount64();
    ULONGLONG idle_since = last_service_check;
    for (;;) {
        std::array<HANDLE, broker_slot_count * 2> wait_handles{};
        for (size_t index = 0; index < broker_slot_count; ++index) {
            wait_handles[index] = requests[index];
            wait_handles[broker_slot_count + index] = desktop_channels[index].request_event()
                ? desktop_channels[index].request_event() : idle_desktop_events[index];
        }
        const DWORD waited = WaitForMultipleObjects(static_cast<DWORD>(wait_handles.size()),
                                                     wait_handles.data(), FALSE, 500);
        if (waited == WAIT_FAILED) {
            for (HANDLE event : requests) CloseHandle(event);
            for (HANDLE event : idle_desktop_events) CloseHandle(event);
            fail("Wait for Binder client request");
        }

        std::array<LONG, broker_slot_count * 2> disconnected_processes{};
        size_t disconnected_count = 0;
        for (size_t index = 0; index < broker_slot_count; ++index) {
            auto& slot = control->slots[index];
            const LONG slot_generation = slot.generation;
            const LONG owner_pid = slot.owner_pid;
            if (slot_generations[index] != slot_generation) {
                if (slot_owners[index] > 0 && slot_owners[index] != owner_pid)
                    disconnected_processes[disconnected_count++] = slot_owners[index];
                desktop_channels[index] = DesktopTransportServer{};
                slot_generations[index] = slot_generation;
                processed_sequences[index] = 0;
                deferred_reads[index] = false;
                pending_desktop_events[index] = false;
            }
            if (owner_pid > 0) {
                if (slot_owners[index] > 0 && slot_owners[index] != owner_pid)
                    disconnected_processes[disconnected_count++] = slot_owners[index];
                slot_owners[index] = owner_pid;
            } else if (slot_owners[index] > 0) {
                disconnected_processes[disconnected_count++] = slot_owners[index];
                slot_owners[index] = 0;
                deferred_reads[index] = false;
                pending_desktop_events[index] = false;
                desktop_channels[index] = DesktopTransportServer{};
            }
            if (!slot.claimed) continue;
            if (owner_pid <= 0) continue;
            Handle owner(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(owner_pid)));
            if (!owner.get()) {
                binder_state.remove_process(static_cast<uint32_t>(owner_pid));
                desktop_channels[index] = DesktopTransportServer{};
                deferred_reads[index] = false;
                pending_desktop_events[index] = false;
                slot_owners[index] = 0;
                InterlockedExchange(&slot.owner_pid, 0);
                InterlockedExchange(&slot.claimed, 0);
                continue;
            }
            if (WaitForSingleObject(owner.get(), 0) != WAIT_TIMEOUT) {
                binder_state.remove_process(static_cast<uint32_t>(owner_pid));
                desktop_channels[index] = DesktopTransportServer{};
                deferred_reads[index] = false;
                pending_desktop_events[index] = false;
                slot_owners[index] = 0;
                InterlockedExchange(&slot.owner_pid, 0);
                InterlockedExchange(&slot.claimed, 0);
                continue;
            }

            if (!desktop_channels[index].request_event()) {
                try {
                    desktop_channels[index] = DesktopTransportServer::Open(
                        identity.alias_prefix, static_cast<uint32_t>(index),
                        static_cast<uint32_t>(slot_generation),
                        static_cast<uint32_t>(owner_pid));
                } catch (const std::exception&) {
                    // The slot becomes visible only after its client has
                    // created the generation-bound Section and Events.
                    continue;
                }
            }

            Handle section(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE,
                slot_name(base, index, L"").c_str()));
            if (!section.get()) continue;
            View channel_view(MapViewOfFile(section.get(), FILE_MAP_READ | FILE_MAP_WRITE,
                                            0, 0, sizeof(BinderChannel)));
            if (!channel_view.get()) continue;
            auto* channel = static_cast<BinderChannel*>(channel_view.get());
            if (channel->magic != channel_magic || channel->version != channel_version ||
                channel->capacity != channel_capacity || channel->owner_pid != static_cast<uint32_t>(owner_pid) ||
                slot.owner_pid != owner_pid || !slot.claimed) continue;
            const LONG request_length = channel->request_length;
            if (request_length <= 0 || static_cast<size_t>(request_length) > channel_capacity ||
                slot.reply_ready) continue;
            const LONG request_sequence = channel->request_sequence;
            if (processed_sequences[index] == request_sequence && !deferred_reads[index]) continue;
            if (processed_sequences[index] != request_sequence) deferred_reads[index] = false;

            // Protocol operation 0 is a transport fixture. Production Binder
            // requests use a versioned, pointer-free UAPI command envelope.
            if (channel->request[0] == std::byte{0}) {
                std::memcpy(channel->reply, channel->request, static_cast<size_t>(request_length));
                InterlockedExchange(&channel->reply_length, request_length);
                InterlockedExchange(&channel->status, 1);
                processed_sequences[index] = request_sequence;
            } else if (static_cast<size_t>(request_length) >= sizeof(BinderTransportRequest)) {
                bool deferred = false;
                const auto response = binder_write_read_reply(
                    std::span<const std::byte>(channel->request, static_cast<size_t>(request_length)),
                    static_cast<uint32_t>(owner_pid), channel->request_thread_id,
                    deferred, binder_state);
                processed_sequences[index] = request_sequence;
                deferred_reads[index] = deferred;
                if (deferred) continue;
                if (response.size() <= channel_capacity) {
                    std::memcpy(channel->reply, response.data(), response.size());
                    InterlockedExchange(&channel->reply_length, static_cast<LONG>(response.size()));
                    InterlockedExchange(&channel->status, 1);
                } else {
                    channel->reply[0] = std::byte{0xff};
                    InterlockedExchange(&channel->reply_length, 1);
                    InterlockedExchange(&channel->status, 2);
                }
            } else {
                channel->reply[0] = std::byte{0xff};
                InterlockedExchange(&channel->reply_length, 1);
                InterlockedExchange(&channel->status, 2);
                processed_sequences[index] = request_sequence;
            }
            InterlockedExchange(&channel->reply_sequence, channel->request_sequence);
            MemoryBarrier();
            InterlockedExchange(&slot.reply_ready, 1);
            Handle reply(OpenEventW(EVENT_MODIFY_STATE, FALSE,
                slot_name(base, index, L"Reply").c_str()));
            if (reply.get()) SetEvent(reply.get());
        }

        for (size_t index = 0; index < desktop_channels.size(); ++index) {
            auto& desktop_channel = desktop_channels[index];
            if (!desktop_channel.request_event()) continue;
            if (pending_desktop_events[index]) {
                const auto sent = desktop_channel.SendEvent(desktop_event_replies[index], 0);
                if (sent == DesktopTransportResult::QueueFull) continue;
                if (sent != DesktopTransportResult::Success) {
                    pending_desktop_events[index] = false;
                    continue;
                }
                pending_desktop_events[index] = false;
            }
            for (size_t records = 0; records < desktop_transport_queue_capacity; ++records) {
                DesktopRequestRecord request{};
                const auto received = desktop_channel.ReceiveRequest(request);
                if (received == DesktopTransportResult::Empty ||
                    received == DesktopTransportResult::TimedOut) break;

                DesktopEventRecord response{};
                response.task_id = request.task_id;
                response.display_id = request.display_id;
                response.kind = DesktopEventKind::Rejected;
                response.status = ERROR_INVALID_DATA;
                if (received == DesktopTransportResult::Success) {
                    response.status = ERROR_NOT_FOUND;
                    const auto task = binder_state.desktop_state.FindTask(request.task_id);
                    if (request.kind == DesktopRequestKind::QueryRunningTask) {
                        // Single-instance query from a launching process: the
                        // package name travels in the text field. Focus the
                        // existing task so the reply (and the user's window)
                        // reflects it, then report it via TaskState below.
                        std::string package_name;
                        bool ascii = request.text_length > 0;
                        for (uint32_t i = 0; ascii && i < request.text_length; ++i) {
                            const auto ch = request.text[i];
                            if (ch == 0 || ch >= 128) ascii = false;
                            else package_name.push_back(static_cast<char>(ch));
                        }
                        if (ascii) {
                            if (const auto running = binder_state.desktop_state
                                    .FindTaskForPackage(package_name, 0, request.display_id)) {
                                binder_state.desktop_state.SetFocusedTask(
                                    running->task_id, running->generation);
                                response.task_id = running->task_id;
                                response.code = running->client_id;
                                response.status = ERROR_SUCCESS;
                            }
                        }
                    } else if (request.kind == DesktopRequestKind::RegisterRunningTask) {
                        // Single-instance announcement: create a task owned
                        // by this client for the package named in `text`.
                        // Removed automatically on client disconnect via
                        // remove_process -> DesktopState::RemoveClient.
                        std::string package_name;
                        bool ascii = request.text_length > 0;
                        for (uint32_t i = 0; ascii && i < request.text_length; ++i) {
                            const auto ch = request.text[i];
                            if (ch == 0 || ch >= 128) ascii = false;
                            else package_name.push_back(static_cast<char>(ch));
                        }
                        if (ascii) {
                            // Race-free check-and-register (broker loop is
                            // single-threaded): a task owned by another
                            // client means an instance is already running.
                            const auto existing = binder_state.desktop_state
                                .FindTaskForPackage(package_name, 0, request.display_id);
                            if (existing && existing->client_id != desktop_channel.client_id()) {
                                binder_state.desktop_state.SetFocusedTask(
                                    existing->task_id, existing->generation);
                                response.task_id = existing->task_id;
                                response.status = ERROR_ALREADY_EXISTS;
                            } else {
                                DesktopTaskSpec spec{};
                                spec.client_id = desktop_channel.client_id();
                                spec.display_id = request.display_id;
                                spec.user_id = 0;
                                spec.package_name = package_name;
                                spec.task_affinity = package_name;
                                spec.activity_component = package_name + "/.MainActivity";
                                if (const auto created = binder_state.desktop_state.CreateTask(spec)) {
                                    response.task_id = created->task_id;
                                    response.status = ERROR_SUCCESS;
                                }
                            }
                        }
                    } else
                    if (request.kind == DesktopRequestKind::Input) {
                        if (task && task->client_id == desktop_channel.client_id() &&
                            task->display_id == request.display_id) {
                            response.kind = DesktopEventKind::Input;
                            response.status = ERROR_SUCCESS;
                            response.input_kind = request.input_kind;
                            response.code = request.code;
                            response.modifiers = request.modifiers;
                            response.value_x = request.value_x;
                            response.value_y = request.value_y;
                            response.text_length = request.text_length;
                            response.text = request.text;
                        } else if (task) {
                            response.status = ERROR_ACCESS_DENIED;
                        }
                    } else if (task && task->client_id != desktop_channel.client_id()) {
                        response.status = ERROR_ACCESS_DENIED;
                    } else if (request.kind == DesktopRequestKind::UpdateWindow &&
                        binder_state.desktop_state.UpdateWindow(request.task_id,
                            request.expected_generation, request.windowing_mode, request.bounds)) {
                        response.status = ERROR_SUCCESS;
                    } else if (request.kind == DesktopRequestKind::FocusTask &&
                        binder_state.desktop_state.SetFocusedTask(request.task_id,
                            request.expected_generation)) {
                        response.status = ERROR_SUCCESS;
                    } else if (request.kind == DesktopRequestKind::SetVisibility &&
                        binder_state.desktop_state.SetVisible(request.task_id,
                            request.expected_generation, request.visible != 0)) {
                        response.status = ERROR_SUCCESS;
                    } else if (request.kind == DesktopRequestKind::CloseTask &&
                        binder_state.desktop_state.RemoveTask(request.task_id,
                            request.expected_generation)) {
                        response.kind = DesktopEventKind::TaskClosed;
                        response.status = ERROR_SUCCESS;
                    }
                    if (response.status == ERROR_SUCCESS &&
                        response.kind != DesktopEventKind::Input &&
                        response.kind != DesktopEventKind::TaskClosed) {
                        response.kind = DesktopEventKind::TaskState;
                        if (const auto updated = binder_state.desktop_state.FindTask(response.task_id)) {
                            response.generation = updated->generation;
                            response.bounds = updated->bounds;
                            response.windowing_mode = updated->windowing_mode;
                            response.visible = updated->visible ? 1 : 0;
                        }
                    }
                }
                const auto sent = desktop_channel.SendEvent(response, 0);
                if (sent == DesktopTransportResult::QueueFull) {
                    desktop_event_replies[index] = response;
                    pending_desktop_events[index] = true;
                    break;
                }
                if (sent != DesktopTransportResult::Success) break;
            }
        }

        for (size_t index = 0; index < disconnected_count; ++index) {
            const LONG pid = disconnected_processes[index];
            bool still_connected = false;
            for (LONG connected_pid : slot_owners) {
                if (connected_pid == pid) {
                    still_connected = true;
                    break;
                }
            }
            if (!still_connected) binder_state.remove_process(static_cast<uint32_t>(pid));
        }

        if (GetTickCount64() - last_service_check >= 500) {
            services_running = services.Refresh();
            last_service_check = GetTickCount64();
        }
        bool has_clients = services_running;
        for (const auto& slot : control->slots) {
            if (slot.claimed && slot.owner_pid > 0) {
                has_clients = true;
                break;
            }
        }
        if (has_clients) {
            idle_since = GetTickCount64();
        } else if (GetTickCount64() - idle_since >= broker_idle_shutdown_ms &&
                   InterlockedCompareExchange(&control->state, broker_stopping, broker_ready) == broker_ready) {
            bool attached_during_shutdown = false;
            for (const auto& slot : control->slots) {
                if (slot.claimed && slot.owner_pid > 0) {
                    attached_during_shutdown = true;
                    break;
                }
            }
            if (attached_during_shutdown) {
                InterlockedExchange(&control->state, broker_ready);
                idle_since = GetTickCount64();
            } else {
                for (HANDLE event : requests) CloseHandle(event);
                for (HANDLE event : idle_desktop_events) CloseHandle(event);
                return 0;
            }
        }
    }
}

} // namespace winand::ipc
