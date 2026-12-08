#pragma once

#include "winand/binder/parcel.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

struct BuiltinReplyMetadata {
    uint64_t data_size{};
    uint64_t offsets_size{};
    uint64_t offsets_offset{};
    std::vector<std::byte> ancillary;
};

class BuiltinReplyContext {
public:
    virtual ~BuiltinReplyContext() = default;
    virtual bool CreateDisplayEventChannel(uint32_t caller_pid,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) = 0;
};

class BuiltinSurfaceComposer final {
public:
    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
        std::vector<std::byte>& result, uint32_t connection_handle,
        uint32_t caller_pid, BuiltinReplyContext& context,
        BuiltinReplyMetadata& metadata);
};

class BuiltinDisplayEventConnection final {
public:
    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
        std::vector<std::byte>& result, uint32_t related_handle,
        uint32_t caller_pid, BuiltinReplyContext& context,
        BuiltinReplyMetadata& metadata);
};

} // namespace winand::ipc::binder
