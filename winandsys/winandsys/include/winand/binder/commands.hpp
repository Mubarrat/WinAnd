#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace winand::ipc::binder::kernel {

inline constexpr uint32_t ioc_none = 0;
inline constexpr uint32_t ioc_write = 1;
inline constexpr uint32_t ioc_read = 2;

consteval uint32_t Ioctl(uint32_t direction, uint32_t type, uint32_t number,
                         size_t payload_size) {
    if (direction > 3 || type > 0xff || number > 0xff || payload_size > 0x3fff)
        throw "Binder ioctl component exceeds the Linux _IOC field width";
    return (direction << 30) | (static_cast<uint32_t>(payload_size) << 16) |
           (type << 8) | number;
}

template <uint8_t First, uint8_t Second, uint8_t Third, uint8_t Fourth>
consteval uint32_t FourCC() noexcept {
    return (static_cast<uint32_t>(First) << 24) |
           (static_cast<uint32_t>(Second) << 16) |
           (static_cast<uint32_t>(Third) << 8) |
           static_cast<uint32_t>(Fourth);
}

constexpr size_t PayloadSize(uint32_t command) noexcept {
    return (command >> 16) & UINT32_C(0x3fff);
}

inline constexpr uint32_t system_interface_token = FourCC<'S', 'Y', 'S', 'T'>();
inline constexpr uint32_t stability_none = 0;
inline constexpr uint32_t stability_system = 12;
inline constexpr uint32_t binder_object_type = FourCC<'s', 'b', '*', 0x85>();
inline constexpr uint32_t handle_object_type = FourCC<'s', 'h', '*', 0x85>();
inline constexpr uint32_t weak_binder_object_type = FourCC<'w', 'b', '*', 0x85>();
inline constexpr uint32_t weak_handle_object_type = FourCC<'w', 'h', '*', 0x85>();
inline constexpr uint32_t file_descriptor_object_type = FourCC<'f', 'd', '*', 0x85>();

inline constexpr uint32_t flat_binder_flag_priority_mask = 0x00ff;
inline constexpr uint32_t flat_binder_flag_accepts_fds = 0x0100;
inline constexpr uint32_t flat_binder_flag_sched_policy_mask = 0x0600;
inline constexpr uint32_t flat_binder_flag_inherit_rt = 0x0800;
inline constexpr uint32_t flat_binder_flag_txn_security_context = 0x1000;
inline constexpr uint32_t flat_binder_flag_valid_mask =
    flat_binder_flag_priority_mask | flat_binder_flag_accepts_fds |
    flat_binder_flag_sched_policy_mask | flat_binder_flag_inherit_rt |
    flat_binder_flag_txn_security_context;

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

struct BinderTransactionDataSecctx64 {
    BinderTransactionData64 transaction;
    uint64_t security_context;
};

struct BinderTransactionDataSg64 {
    BinderTransactionData64 transaction;
    uint64_t buffers_size;
};

struct FlatBinderObject64 {
    uint32_t type;
    uint32_t flags;
    union {
        uint64_t binder;
        uint32_t handle;
    } target;
    uint64_t cookie;
};

struct BinderWriteRead64 {
    uint64_t write_size;
    uint64_t write_consumed;
    uint64_t write_buffer;
    uint64_t read_size;
    uint64_t read_consumed;
    uint64_t read_buffer;
};

struct BinderPointerCookie64 {
    uint64_t pointer;
    uint64_t cookie;
};

#pragma pack(push, 1)
struct BinderHandleCookie64 {
    uint32_t handle;
    uint64_t cookie;
};
#pragma pack(pop)

struct BinderPriorityDescriptor {
    int32_t priority;
    uint32_t descriptor;
};

struct BinderPriorityPointerCookie64 {
    int32_t priority;
    uint64_t pointer;
    uint64_t cookie;
};

struct BinderFrozenStateInfo64 {
    uint64_t cookie;
    uint32_t frozen;
    uint32_t reserved;
};

inline constexpr uint32_t binder_version = Ioctl(ioc_read | ioc_write, 'b', 9, sizeof(int32_t));
inline constexpr uint32_t binder_set_max_threads = Ioctl(ioc_write, 'b', 5, sizeof(uint32_t));
inline constexpr uint32_t binder_write_read = Ioctl(ioc_read | ioc_write, 'b', 1,
                                                     sizeof(BinderWriteRead64));
inline constexpr uint32_t binder_enable_oneway_spam_detection = Ioctl(ioc_write, 'b', 16,
                                                                        sizeof(uint32_t));

inline constexpr uint32_t bc_transaction = Ioctl(ioc_write, 'c', 0, sizeof(BinderTransactionData64));
inline constexpr uint32_t bc_reply = Ioctl(ioc_write, 'c', 1, sizeof(BinderTransactionData64));
inline constexpr uint32_t bc_acquire_result = Ioctl(ioc_write, 'c', 2, sizeof(int32_t));
inline constexpr uint32_t bc_free_buffer = Ioctl(ioc_write, 'c', 3, sizeof(uint64_t));
inline constexpr uint32_t bc_increfs = Ioctl(ioc_write, 'c', 4, sizeof(uint32_t));
inline constexpr uint32_t bc_acquire = Ioctl(ioc_write, 'c', 5, sizeof(uint32_t));
inline constexpr uint32_t bc_release = Ioctl(ioc_write, 'c', 6, sizeof(uint32_t));
inline constexpr uint32_t bc_decrefs = Ioctl(ioc_write, 'c', 7, sizeof(uint32_t));
inline constexpr uint32_t bc_increfs_done = Ioctl(ioc_write, 'c', 8, sizeof(BinderPointerCookie64));
inline constexpr uint32_t bc_acquire_done = Ioctl(ioc_write, 'c', 9, sizeof(BinderPointerCookie64));
inline constexpr uint32_t bc_attempt_acquire = Ioctl(ioc_write, 'c', 10, sizeof(BinderPriorityDescriptor));
inline constexpr uint32_t bc_register_looper = Ioctl(ioc_none, 'c', 11, 0);
inline constexpr uint32_t bc_enter_looper = Ioctl(ioc_none, 'c', 12, 0);
inline constexpr uint32_t bc_exit_looper = Ioctl(ioc_none, 'c', 13, 0);
inline constexpr uint32_t bc_request_death_notification = Ioctl(ioc_write, 'c', 14,
                                                                 sizeof(BinderHandleCookie64));
inline constexpr uint32_t bc_clear_death_notification = Ioctl(ioc_write, 'c', 15,
                                                               sizeof(BinderHandleCookie64));
inline constexpr uint32_t bc_dead_binder_done = Ioctl(ioc_write, 'c', 16, sizeof(uint64_t));
inline constexpr uint32_t bc_transaction_sg = Ioctl(ioc_write, 'c', 17,
                                                     sizeof(BinderTransactionDataSg64));
inline constexpr uint32_t bc_reply_sg = Ioctl(ioc_write, 'c', 18,
                                               sizeof(BinderTransactionDataSg64));
inline constexpr uint32_t bc_request_freeze_notification = Ioctl(ioc_write, 'c', 19,
                                                                  sizeof(BinderHandleCookie64));
inline constexpr uint32_t bc_clear_freeze_notification = Ioctl(ioc_write, 'c', 20,
                                                                sizeof(BinderHandleCookie64));
inline constexpr uint32_t bc_freeze_notification_done = Ioctl(ioc_write, 'c', 21,
                                                               sizeof(uint64_t));

inline constexpr uint32_t br_transaction = Ioctl(ioc_read, 'r', 2, sizeof(BinderTransactionData64));
inline constexpr uint32_t br_transaction_secctx = Ioctl(ioc_read, 'r', 2,
                                                         sizeof(BinderTransactionDataSecctx64));
inline constexpr uint32_t br_reply = Ioctl(ioc_read, 'r', 3, sizeof(BinderTransactionData64));
inline constexpr uint32_t br_error = Ioctl(ioc_read, 'r', 0, sizeof(int32_t));
inline constexpr uint32_t br_ok = Ioctl(ioc_none, 'r', 1, 0);
inline constexpr uint32_t br_acquire_result = Ioctl(ioc_read, 'r', 4, sizeof(int32_t));
inline constexpr uint32_t br_dead_reply = Ioctl(ioc_none, 'r', 5, 0);
inline constexpr uint32_t br_transaction_complete = Ioctl(ioc_none, 'r', 6, 0);
inline constexpr uint32_t br_increfs = Ioctl(ioc_read, 'r', 7, sizeof(BinderPointerCookie64));
inline constexpr uint32_t br_acquire = Ioctl(ioc_read, 'r', 8, sizeof(BinderPointerCookie64));
inline constexpr uint32_t br_release = Ioctl(ioc_read, 'r', 9, sizeof(BinderPointerCookie64));
inline constexpr uint32_t br_decrefs = Ioctl(ioc_read, 'r', 10, sizeof(BinderPointerCookie64));
inline constexpr uint32_t br_attempt_acquire = Ioctl(ioc_read, 'r', 11,
                                                      sizeof(BinderPriorityPointerCookie64));
inline constexpr uint32_t br_noop = Ioctl(ioc_none, 'r', 12, 0);
inline constexpr uint32_t br_spawn_looper = Ioctl(ioc_none, 'r', 13, 0);
inline constexpr uint32_t br_finished = Ioctl(ioc_none, 'r', 14, 0);
inline constexpr uint32_t br_dead_binder = Ioctl(ioc_read, 'r', 15, sizeof(uint64_t));
inline constexpr uint32_t br_clear_death_notification_done = Ioctl(ioc_read, 'r', 16,
                                                                    sizeof(uint64_t));
inline constexpr uint32_t br_failed_reply = Ioctl(ioc_none, 'r', 17, 0);
inline constexpr uint32_t br_frozen_reply = Ioctl(ioc_none, 'r', 18, 0);
inline constexpr uint32_t br_oneway_spam_suspect = Ioctl(ioc_none, 'r', 19, 0);
inline constexpr uint32_t br_transaction_pending_frozen = Ioctl(ioc_none, 'r', 20, 0);
inline constexpr uint32_t br_frozen_binder = Ioctl(ioc_read, 'r', 21,
                                                    sizeof(BinderFrozenStateInfo64));
inline constexpr uint32_t br_clear_freeze_notification_done = Ioctl(ioc_read, 'r', 22,
                                                                     sizeof(uint64_t));

inline constexpr auto supported_write_commands = std::array{
    bc_transaction, bc_reply, bc_free_buffer, bc_increfs, bc_acquire, bc_release,
    bc_decrefs, bc_increfs_done, bc_acquire_done, bc_attempt_acquire,
    bc_register_looper, bc_enter_looper, bc_exit_looper,
    bc_request_death_notification, bc_clear_death_notification, bc_dead_binder_done};

inline constexpr auto supported_read_commands = std::array{
    br_transaction, br_reply, br_dead_reply, br_transaction_complete,
    br_noop, br_dead_binder, br_clear_death_notification_done, br_failed_reply};

constexpr bool IsWriteCommand(uint32_t command) noexcept {
    return std::find(supported_write_commands.begin(), supported_write_commands.end(), command) !=
           supported_write_commands.end();
}

constexpr bool IsReadCommand(uint32_t command) noexcept {
    return std::find(supported_read_commands.begin(), supported_read_commands.end(), command) !=
           supported_read_commands.end();
}

static_assert(sizeof(BinderTransactionData64) == 64);
static_assert(sizeof(BinderTransactionDataSecctx64) == 72);
static_assert(sizeof(BinderTransactionDataSg64) == 72);
static_assert(sizeof(FlatBinderObject64) == 24);
static_assert(sizeof(BinderWriteRead64) == 48);
static_assert(sizeof(BinderPointerCookie64) == 16);
static_assert(sizeof(BinderHandleCookie64) == 12);
static_assert(sizeof(BinderPriorityDescriptor) == 8);
static_assert(sizeof(BinderPriorityPointerCookie64) == 24);
static_assert(sizeof(BinderFrozenStateInfo64) == 16);
static_assert(binder_version == UINT32_C(0xc0046209));
static_assert(binder_set_max_threads == UINT32_C(0x40046205));
static_assert(binder_write_read == UINT32_C(0xc0306201));
static_assert(bc_transaction == UINT32_C(0x40406300));
static_assert(bc_transaction_sg == UINT32_C(0x40486311));
static_assert(bc_request_death_notification == UINT32_C(0x400c630e));
static_assert(br_transaction == UINT32_C(0x80407202));
static_assert(br_transaction_secctx == UINT32_C(0x80487202));
static_assert(system_interface_token == UINT32_C(0x53595354));
static_assert(binder_object_type == UINT32_C(0x73622a85));
static_assert(file_descriptor_object_type == UINT32_C(0x66642a85));

} // namespace winand::ipc::binder::kernel
