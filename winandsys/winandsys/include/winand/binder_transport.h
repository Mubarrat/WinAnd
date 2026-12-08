#pragma once

#include <cstdint>

namespace winand::ipc {

inline constexpr uint32_t binder_transport_magic = UINT32_C(0x50494257); // WBIP
inline constexpr uint16_t binder_transport_version = 3;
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
    uint32_t ancillary_bytes;
    int32_t status;
};

// Ancillary records describe Windows socket capabilities associated with
// BINDER_TYPE_FD objects. Offsets are relative to the transaction's Parcel
// data and to the ancillary byte block, respectively.
struct BinderTransportAncillaryHeader {
    uint32_t fd_count;
    uint32_t records_bytes;
};

struct BinderTransportFdRecord {
    uint64_t object_offset;
    uint32_t protocol_info_offset;
    uint32_t protocol_info_size;
    uint32_t flags;
    uint32_t reserved;
};

inline constexpr uint32_t binder_transport_fd_fixed_224_byte_records = 1;

static_assert(sizeof(BinderTransportRequest) == 16);
static_assert(sizeof(BinderTransportReply) == 28);
static_assert(sizeof(BinderTransportAncillaryHeader) == 8);
static_assert(sizeof(BinderTransportFdRecord) == 24);

} // namespace winand::ipc
