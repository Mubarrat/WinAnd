#pragma once

#include "winand/binder/parcel.hpp"

#include <cstdint>
#include <span>
#include <string_view>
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
    virtual uint32_t CreateDisplayEventConnection(uint32_t caller_pid) = 0;
    virtual bool CreateDisplayEventChannel(uint32_t caller_pid,
        uint32_t connection_handle,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) = 0;
    virtual bool RequestNextVsync(uint32_t caller_pid,
        uint32_t connection_handle) = 0;
    virtual bool CreateSurfaceComposerClient(uint32_t caller_pid,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) = 0;
    virtual bool CreateSurfaceComposerLayer(uint32_t caller_pid,
        uint32_t client_handle, std::string_view name,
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

class BuiltinSurfaceComposerClient final {
public:
    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
        std::vector<std::byte>& result, uint32_t related_handle,
        uint32_t caller_pid, BuiltinReplyContext& context,
        BuiltinReplyMetadata& metadata);
};

class BuiltinSurfaceLayer final {
public:
    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
        std::vector<std::byte>& result, uint32_t related_handle,
        uint32_t caller_pid, BuiltinReplyContext& context,
        BuiltinReplyMetadata& metadata);
};

} // namespace winand::ipc::binder
