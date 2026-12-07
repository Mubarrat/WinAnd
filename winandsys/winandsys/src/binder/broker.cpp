#include "winand/runtime_namespace.h"
#include "winand/runtime_services.h"
#include "winand/binder_transport.h"
#include "winand/binder/aidl.hpp"
#include "winand/binder/services/activity_client_controller.hpp"
#include "winand/binder/services/activity_task_manager.hpp"
#include "winand/binder/services/connectivity_manager.hpp"
#include "winand/binder/services/display_manager.hpp"
#include "winand/binder/services/job_scheduler.hpp"
#include "winand/binder/services/notification_manager.hpp"
#include "winand/binder/services/package_manager.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwchar>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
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

struct BinderTransactionData64 {
    uint32_t target_handle;
    uint32_t target_padding;
    uint64_t cookie;
    uint32_t code;
    uint32_t flags;
    uint32_t sender_pid;
    uint32_t sender_euid;
    uint64_t data_size;
    uint64_t offsets_size;
    uint64_t buffer;
    uint64_t offsets;
};

static_assert(sizeof(BinderTransactionData64) == 64);

enum class BuiltinServiceId : uint32_t {
    activity_task,
    connectivity,
    display,
    jobscheduler,
    notification,
    package,
};

using BuiltinServiceMap = binder::ServiceMap<
    binder::ServiceEntry<"activity_task", BuiltinServiceId::activity_task>,
    binder::ServiceEntry<"connectivity", BuiltinServiceId::connectivity>,
    binder::ServiceEntry<"display", BuiltinServiceId::display>,
    binder::ServiceEntry<"jobscheduler", BuiltinServiceId::jobscheduler>,
    binder::ServiceEntry<"notification", BuiltinServiceId::notification>,
    binder::ServiceEntry<"package", BuiltinServiceId::package>>;

static_assert(BuiltinServiceMap::Find("display") ==
              static_cast<uint32_t>(BuiltinServiceId::display));

struct BinderServiceNode {
    uint64_t id{};
    uint32_t owner_pid{};
    uint32_t flags{};
    uint64_t binder{};
    uint64_t cookie{};
    uint32_t stability{12}; // libbinder SYSTEM stability.
    bool builtin_job_scheduler{};
    bool builtin_connectivity{};
    bool builtin_package_manager{};
    bool builtin_activity_task_manager{};
    bool builtin_activity_client_controller{};
    bool builtin_display_manager{};
    bool builtin_notification_manager{};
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

struct BinderBrokerState {
    std::map<std::u16string, BinderServiceNode, std::less<>> services;
    std::map<uint64_t, BinderServiceNode> nodes;
    std::map<std::tuple<uint32_t, uint64_t, uint64_t>, uint64_t> local_nodes;
    std::map<std::pair<uint32_t, uint64_t>, uint32_t> node_handles;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> handles;
    std::map<std::pair<uint32_t, uint32_t>, BinderDeathRegistration> death_notifications;
    std::map<uint32_t, uint32_t> next_handle;
    std::map<uint32_t, std::deque<BinderDelivery>> incoming;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<BinderPendingCall>> pending_calls;
    uint64_t next_node_id{1};
    uint64_t next_transaction_id{1};

    const BinderServiceNode* local_node(uint32_t pid, uint64_t binder, uint64_t cookie,
                                        uint32_t flags, uint32_t stability = 12) {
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

    void register_job_scheduler() {
        constexpr std::u16string_view name = u"jobscheduler";
        if (services.contains(name)) return;
        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_job_scheduler = true;
        services.emplace(name, service);
    }

    void register_connectivity() {
        constexpr std::u16string_view name = u"connectivity";
        if (services.contains(name)) return;
        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_connectivity = true;
        services.emplace(name, service);
    }

    void register_package_manager() {
        constexpr std::u16string_view name = u"package";
        if (services.contains(name)) return;
        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_package_manager = true;
        services.emplace(name, service);
    }

    void register_activity_task_manager() {
        constexpr std::u16string_view name = u"activity_task";
        if (services.contains(name)) return;
        BinderServiceNode controller{};
        controller.id = next_node_id++;
        controller.builtin_activity_client_controller = true;
        nodes.emplace(controller.id, controller);

        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_activity_task_manager = true;
        services.emplace(name, service);
    }

    void register_display_manager() {
        constexpr std::u16string_view name = u"display";
        if (services.contains(name)) return;
        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_display_manager = true;
        services.emplace(name, service);
    }

    void register_notification_manager() {
        constexpr std::u16string_view name = u"notification";
        if (services.contains(name)) return;
        BinderServiceNode service{};
        service.id = next_node_id++;
        service.builtin_notification_manager = true;
        services.emplace(name, service);
    }

    void remove_process(uint32_t pid) {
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
        for (auto iterator = death_notifications.begin(); iterator != death_notifications.end();) {
            const auto handle = handles.find(iterator->first);
            if (iterator->first.first == pid || handle == handles.end() ||
                std::find(dead_nodes.begin(), dead_nodes.end(), iterator->second.node_id) != dead_nodes.end()) {
                if (iterator->first.first != pid && handle != handles.end() &&
                    std::find(dead_nodes.begin(), dead_nodes.end(), iterator->second.node_id) != dead_nodes.end()) {
                    BinderDelivery delivery{};
                    delivery.command = 0x8008720f; // BR_DEAD_BINDER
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
                    dead_reply.command = 0x7205; // BR_DEAD_REPLY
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
                    delivery.command = 0x7205; // BR_DEAD_REPLY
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

        const bool weak = original_type == 0x77622a85 || original_type == 0x77682a85;
        const bool local = original_type == 0x73622a85 || original_type == 0x77622a85;
        if (!local && original_type != 0x73682a85 && original_type != 0x77682a85)
            return false;
        if (local && value == 0 && cookie == 0) continue;
        if (!local && value > UINT32_MAX) return false;

        const BinderServiceNode* node = local
            ? state.local_node(source_pid, value, cookie, flags)
            : state.resolve_handle(source_pid, static_cast<uint32_t>(value));
        if (!node) return false;

        const bool delivered_local = node->owner_pid == destination_pid;
        const uint32_t translated_type = delivered_local
            ? (weak ? 0x77622a85 : 0x73622a85)
            : (weak ? 0x77682a85 : 0x73682a85);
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
        binder_transport_write_read, 0, 0, 0, 0};
    std::vector<std::byte> commands;
    std::vector<std::byte> payload_data;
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
                size_t payload = 0;
                enum class Effect { none, transaction, reply, unsupported } effect = Effect::none;
                switch (command) {
                case 0x40406300: // BC_TRANSACTION
                case 0x40406301: // BC_REPLY
                    payload = 64; effect = command == 0x40406300 ? Effect::transaction : Effect::reply; break;
                case 0x40086303: // BC_FREE_BUFFER
                case 0x40086310: // BC_DEAD_BINDER_DONE
                    payload = 8; break;
                case 0x40046304: // BC_INCREFS
                case 0x40046305: // BC_ACQUIRE
                case 0x40046306: // BC_RELEASE
                case 0x40046307: // BC_DECREFS
                    payload = 4; break;
                case 0x40106308: // BC_INCREFS_DONE
                case 0x40106309: // BC_ACQUIRE_DONE
                    payload = 16; break;
                case 0x4008630a: // BC_ATTEMPT_ACQUIRE
                    payload = 8; break;
                case 0x630b: // BC_REGISTER_LOOPER
                case 0x630c: // BC_ENTER_LOOPER
                case 0x630d: // BC_EXIT_LOOPER
                    break;
                case 0x400c630e: // BC_REQUEST_DEATH_NOTIFICATION
                case 0x400c630f: // BC_CLEAR_DEATH_NOTIFICATION
                    payload = 12; break;
                default:
                    reply.status = 25; // ENOTTY: unknown Binder command
                    break;
                }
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
                    constexpr uint64_t minimum_object_size = 24;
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
                    append_u32(commands, 0x7206); // BR_TRANSACTION_COMPLETE
                    const uint32_t target_handle = load_u32(command_payload);
                    const uint32_t transaction_code = load_u32(command_payload + 16);
                    const uint32_t flags = load_u32(command_payload + 20);
                    constexpr uint32_t one_way = 1;
                    const bool ping = target_handle == 0 && transaction_code == 0x5f504e47;
                    bool builtin_ping = false;
                    uint64_t data_size = 0;
                    uint64_t offsets_size = 0;
                    uint64_t payload_offset = 0;
                    uint64_t offsets_offset = 0;
                    constexpr uint32_t interface_transaction = 0x5f4e5446;
                    if (target_handle == 0 && transaction_code == interface_transaction) {
                        // IBinder::getInterfaceDescriptor reads a String16 directly.
                        constexpr std::u16string_view descriptor = u"android.os.IServiceManager";
                        append_u32(payload_data, static_cast<uint32_t>(descriptor.size()));
                        const auto* bytes = reinterpret_cast<const std::byte*>(descriptor.data());
                        payload_data.insert(payload_data.end(), bytes, bytes + descriptor.size() * sizeof(char16_t));
                        payload_data.resize((payload_data.size() + sizeof(char16_t) + 3) & ~size_t{3});
                        data_size = payload_data.size();
                    } else if (target_handle == 0 && transaction_code >= 1 && transaction_code <= 6) {
                        const auto data_begin = static_cast<size_t>(transaction.buffer);
                        const auto parcel = request.subspan(data_begin,
                            static_cast<size_t>(transaction.data_size));
                        size_t parcel_cursor = 0;
                        constexpr uint32_t system_binder_header = 0x53595354; // B_PACK_CHARS('S','Y','S','T')
                        if (parcel.size() < 3 * sizeof(uint32_t)) {
                            reply.status = 22;
                            break;
                        }
                        uint32_t strict_mode{}, work_source{}, binder_header{};
                        std::memcpy(&strict_mode, parcel.data(), sizeof(strict_mode));
                        std::memcpy(&work_source, parcel.data() + sizeof(strict_mode), sizeof(work_source));
                        std::memcpy(&binder_header, parcel.data() + 2 * sizeof(uint32_t), sizeof(binder_header));
                        if (binder_header != system_binder_header) {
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
                            if (type != 0x73622a85) { // BINDER_TYPE_BINDER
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
                            state.services.insert_or_assign(std::move(service_name), *node);
                            append_u32(payload_data, 0); // AIDL no-exception result
                            data_size = sizeof(uint32_t);
                        } else {
                            if (const auto builtin = BuiltinServiceMap::Find(service_name)) {
                                switch (static_cast<BuiltinServiceId>(*builtin)) {
                                case BuiltinServiceId::activity_task:
                                    state.register_activity_task_manager();
                                    break;
                                case BuiltinServiceId::connectivity:
                                    state.register_connectivity();
                                    break;
                                case BuiltinServiceId::display:
                                    state.register_display_manager();
                                    break;
                                case BuiltinServiceId::jobscheduler:
                                    state.register_job_scheduler();
                                    break;
                                case BuiltinServiceId::notification:
                                    state.register_notification_manager();
                                    break;
                                case BuiltinServiceId::package:
                                    state.register_package_manager();
                                    break;
                                }
                            }
                            const auto found = state.services.find(service_name);
                            if (found != state.services.end()) {
                                const auto& service = found->second;
                                const bool modern = transaction_code == 2 || transaction_code == 4;
                                const uint64_t object_position = modern ? 20 : 4;
                                const uint32_t object_type = service.owner_pid == caller_pid
                                    ? 0x73622a85 : 0x73682a85; // BINDER_TYPE_BINDER/HANDLE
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
                        append_u32(payload_data, 0);   // AIDL no-exception marker
                        append_u32(payload_data, 1);   // Service typed object present
                        append_u32(payload_data, 0);   // Service union: serviceWithMetadata
                        append_u32(payload_data, 1);   // serviceWithMetadata present
                        append_u32(payload_data, 36);  // parcelable size
                        append_u32(payload_data, 0x73622a85); // BINDER_TYPE_BINDER
                        append_u32(payload_data, 0);   // flat_binder_object flags
                        append_u64(payload_data, 0);   // null binder
                        append_u64(payload_data, 0);   // null cookie
                        append_u32(payload_data, 0);   // undeclared null Binder stability
                        append_u32(payload_data, 0);   // isLazyService=false
                        data_size = 52;
                        offsets_size = sizeof(uint64_t);
                        offsets_offset = payload_data.size();
                        append_u64(payload_data, 20); // ServiceWithMetadata.service binder object.
                            } else {
                        // Legacy getService/checkService return a nullable
                        // strong Binder directly.
                        append_u32(payload_data, 0);   // AIDL no-exception marker
                        append_u32(payload_data, 0x73622a85); // BINDER_TYPE_BINDER
                        append_u32(payload_data, 0);   // flat_binder_object flags
                        append_u64(payload_data, 0);   // null binder
                        append_u64(payload_data, 0);   // null cookie
                        append_u32(payload_data, 0);   // undeclared null Binder stability
                        data_size = 32;
                        offsets_size = sizeof(uint64_t);
                        offsets_offset = payload_data.size();
                        append_u64(payload_data, 4); // Nullable Binder object.
                            }
                        }
                    } else if (target_handle != 0) {
                        const auto* target = state.resolve_handle(caller_pid, target_handle);
                        if (!target) {
                            append_u32(commands, 0x7205); // BR_DEAD_REPLY
                        } else if (target->builtin_job_scheduler) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinJobScheduler::Reply(
                                    transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code ==
                                    binder::BuiltinJobScheduler::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_connectivity) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinConnectivityManager::Reply(
                                    transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code ==
                                    binder::BuiltinConnectivityManager::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_display_manager) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinDisplayManager::Reply(transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code == binder::BuiltinDisplayManager::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_notification_manager) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinNotificationManager::Reply(
                                    transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code ==
                                    binder::BuiltinNotificationManager::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_package_manager) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinPackageManager::Reply(
                                    transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code ==
                                    binder::BuiltinPackageManager::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_activity_task_manager) {
                            state.register_activity_task_manager();
                            const auto controller_node = std::find_if(state.nodes.begin(), state.nodes.end(),
                                [](const auto& entry) {
                                    return entry.second.builtin_activity_client_controller;
                                });
                            const uint32_t controller_handle = controller_node == state.nodes.end()
                                ? 0 : state.handle_for(caller_pid, controller_node->first);
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinActivityTaskManager::ReplyWithController(
                                    transaction_code, parcel, controller_handle, payload_data,
                                    data_size, offsets_size, offsets_offset)) {
                                builtin_ping = transaction_code ==
                                    binder::BuiltinActivityTaskManager::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else if (target->builtin_activity_client_controller) {
                            const auto parcel = request.subspan(static_cast<size_t>(transaction.buffer),
                                static_cast<size_t>(transaction.data_size));
                            if (binder::BuiltinActivityClientController::Reply(
                                    transaction_code, parcel, payload_data)) {
                                data_size = payload_data.size();
                                builtin_ping = transaction_code ==
                                    binder::BuiltinActivityClientController::ping_transaction;
                            } else {
                                append_u32(commands, 0x7211); // BR_FAILED_REPLY
                            }
                        } else {
                            BinderDelivery delivery{};
                            delivery.command = 0x80407202; // BR_TRANSACTION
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
                        append_u32(commands, 0x7205); // BR_DEAD_REPLY for an unregistered node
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
                        append_u32(commands, 0x80407203); // BR_REPLY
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
                    append_u32(commands, 0x7206); // BR_TRANSACTION_COMPLETE
                    const auto key = std::pair{caller_pid, caller_thread_id};
                    const auto pending = state.pending_calls.find(key);
                    if (pending == state.pending_calls.end() || pending->second.empty()) {
                        append_u32(commands, 0x7211); // BR_FAILED_REPLY
                    } else {
                        const BinderPendingCall call = pending->second.back();
                        BinderDelivery delivery{};
                        delivery.command = 0x80407203; // BR_REPLY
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
                } else if (command == 0x400c630e) { // BC_REQUEST_DEATH_NOTIFICATION
                    const uint32_t handle = load_u32(command_payload);
                    uint64_t cookie{};
                    std::memcpy(&cookie, command_payload + sizeof(handle), sizeof(cookie));
                    const auto* node = state.resolve_handle(caller_pid, handle);
                    if (!node) {
                        append_u32(commands, 0x7211); // BR_FAILED_REPLY
                    } else {
                        state.death_notifications.insert_or_assign({caller_pid, handle},
                            BinderDeathRegistration{node->id, cookie});
                    }
                } else if (command == 0x400c630f) { // BC_CLEAR_DEATH_NOTIFICATION
                    const uint32_t handle = load_u32(command_payload);
                    uint64_t cookie{};
                    std::memcpy(&cookie, command_payload + sizeof(handle), sizeof(cookie));
                    const auto found = state.death_notifications.find({caller_pid, handle});
                    if (found != state.death_notifications.end()) {
                        cookie = found->second.cookie;
                        state.death_notifications.erase(found);
                    }
                    BinderDelivery delivery{};
                    delivery.command = 0x80087210; // BR_CLEAR_DEATH_NOTIFICATION_DONE
                    delivery.command_value = cookie;
                    state.enqueue(std::move(delivery), caller_pid);
                    if (commands.empty()) {
                        append_u32(commands, 0x7206); // BR_TRANSACTION_COMPLETE
                    }
                } else if (effect == Effect::unsupported) {
                    append_u32(commands, 0x7211); // BR_FAILED_REPLY
                }
            }
            if (reply.status == 0 && cursor == end && parcel_cursor == request.size()) {
                reply.write_consumed = header.write_bytes;
                if (commands.empty() && header.read_capacity >= sizeof(uint32_t)) {
                    auto delivery = state.take_delivery(caller_pid);
                    if (delivery) {
                        const size_t record_size = sizeof(uint32_t) +
                            ((delivery->command == 0x8008720f || delivery->command == 0x80087210)
                                ? sizeof(uint64_t)
                                : (delivery->command == 0x7205 || delivery->command == 0x7211
                                    ? size_t{0} : sizeof(BinderTransactionData64)));
                        if (record_size > header.read_capacity) {
                            state.requeue(std::move(*delivery), caller_pid);
                            reply.status = 105;
                        } else {
                            append_u32(commands, delivery->command);
                            if (delivery->command == 0x8008720f || delivery->command == 0x80087210) {
                                append_u64(commands, delivery->command_value);
                            } else if (delivery->command == 0x7205 || delivery->command == 0x7211) {
                                // BR_DEAD_REPLY and BR_FAILED_REPLY are command-only records.
                            } else {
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
                        append_u32(commands, 0x720c); // BR_NOOP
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
        reply.write_consumed = 0;
    }
    reply.read_bytes = static_cast<uint32_t>(commands.size());
    reply.payload_bytes = static_cast<uint32_t>(payload_data.size());
    std::vector<std::byte> result(sizeof(reply));
    std::memcpy(result.data(), &reply, sizeof(reply));
    result.insert(result.end(), commands.begin(), commands.end());
    result.insert(result.end(), payload_data.begin(), payload_data.end());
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
      reply_event_(std::exchange(other.reply_event_, nullptr)) {}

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
    }
    return *this;
}

void BrokerLease::Close() noexcept {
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
            InterlockedIncrement(&control->slots[selected].generation);
        InterlockedExchange(&control->slots[selected].owner_pid, static_cast<LONG>(GetCurrentProcessId()));
        MemoryBarrier();
        if (control->state != broker_ready || control->process_id != static_cast<LONG>(pid)) {
            InterlockedExchange(&control->slots[selected].owner_pid, 0);
            InterlockedExchange(&control->slots[selected].claimed, 0);
            throw std::runtime_error("winandsys broker is stopping; retry attachment");
        }
        return BrokerLease(section.release(), view.release(), ready_event.release(), process_owner.release(),
            pid, static_cast<uint32_t>(selected), channel_section.release(), channel_view.release(),
            request_event.release(), reply_event.release());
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
    for (size_t index = 0; index < requests.size(); ++index) {
        requests[index] = CreateEventW(nullptr, FALSE, FALSE,
            slot_name(base, index, L"Request").c_str());
        if (!requests[index]) {
            for (HANDLE event : requests) if (event) CloseHandle(event);
            fail("Create Binder request event");
        }
    }

    RuntimeServices services(runtime_directory, identity.alias_prefix);
    BinderBrokerState binder_state;
    std::array<LONG, broker_slot_count> processed_sequences{};
    std::array<LONG, broker_slot_count> slot_generations{};
    std::array<LONG, broker_slot_count> slot_owners{};
    std::array<bool, broker_slot_count> deferred_reads{};
    bool services_running = services.Refresh();
    ULONGLONG last_service_check = GetTickCount64();
    ULONGLONG idle_since = last_service_check;
    for (;;) {
        const DWORD waited = WaitForMultipleObjects(static_cast<DWORD>(requests.size()),
                                                     requests.data(), FALSE, 500);
        if (waited == WAIT_FAILED) {
            for (HANDLE event : requests) CloseHandle(event);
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
                slot_generations[index] = slot_generation;
                processed_sequences[index] = 0;
                deferred_reads[index] = false;
            }
            if (owner_pid > 0) {
                if (slot_owners[index] > 0 && slot_owners[index] != owner_pid)
                    disconnected_processes[disconnected_count++] = slot_owners[index];
                slot_owners[index] = owner_pid;
            } else if (slot_owners[index] > 0) {
                disconnected_processes[disconnected_count++] = slot_owners[index];
                slot_owners[index] = 0;
                deferred_reads[index] = false;
            }
            if (!slot.claimed) continue;
            if (owner_pid <= 0) continue;
            Handle owner(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(owner_pid)));
            if (!owner.get()) {
                binder_state.remove_process(static_cast<uint32_t>(owner_pid));
                deferred_reads[index] = false;
                slot_owners[index] = 0;
                InterlockedExchange(&slot.owner_pid, 0);
                InterlockedExchange(&slot.claimed, 0);
                continue;
            }
            if (WaitForSingleObject(owner.get(), 0) != WAIT_TIMEOUT) {
                binder_state.remove_process(static_cast<uint32_t>(owner_pid));
                deferred_reads[index] = false;
                slot_owners[index] = 0;
                InterlockedExchange(&slot.owner_pid, 0);
                InterlockedExchange(&slot.claimed, 0);
                continue;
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
                return 0;
            }
        }
    }
}

} // namespace winand::ipc
