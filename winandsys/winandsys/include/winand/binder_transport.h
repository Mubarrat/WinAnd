#pragma once

#include <cstdint>

namespace winand::ipc {

inline constexpr uint32_t binder_transport_magic = UINT32_C(0x50494257); // WBIP
inline constexpr uint16_t binder_transport_version = 2;
inline constexpr uint16_t binder_transport_write_read = 1;
inline constexpr uint32_t binder_transport_max_buffer = 1024 * 1024;

// Pointer-free envelope for the x86-64 guest Binder command stream. Commands
// retain their Linux UAPI encoding; the broker validates every command length
// before consuming its fixed-size payload.
// Transaction Parcel bytes and object offsets follow the command stream.
// Transaction buffer fields are offsets from the beginning of the envelope.
struct BinderTransportRequest {
    uint32_t magic;
    uint16_t version;
    uint16_t operation;
    uint32_t write_bytes;
    uint32_t read_capacity;
};

struct BinderTransportReply {
    uint32_t magic;
    uint16_t version;
    uint16_t operation;
    uint32_t write_consumed;
    uint32_t read_bytes;
    uint32_t payload_bytes;
    int32_t status;
};

static_assert(sizeof(BinderTransportRequest) == 16);
static_assert(sizeof(BinderTransportReply) == 24);

} // namespace winand::ipc
