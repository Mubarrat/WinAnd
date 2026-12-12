#include "winand/binder/services/surface_composer.hpp"

#include "winand/binder/commands.hpp"

#include <Windows.h>

#include <chrono>
#include <set>

namespace winand::ipc::binder {
namespace {

bool read_surface_request(ParcelReader& reader, std::string& name) {
    const auto requested_name = reader.ReadString16();
    const auto flags = reader.ReadI32();
    if (!requested_name || requested_name.value->empty() ||
        requested_name.value->size() > 1024 || !flags || reader.Remaining() < 28)
        return false;
    const int utf8_size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        reinterpret_cast<const wchar_t*>(requested_name.value->data()),
        static_cast<int>(requested_name.value->size()), nullptr, 0, nullptr, nullptr);
    if (utf8_size <= 0) return false;
    name.resize(static_cast<size_t>(utf8_size));
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            reinterpret_cast<const wchar_t*>(requested_name.value->data()),
            static_cast<int>(requested_name.value->size()), name.data(), utf8_size,
            nullptr, nullptr) != utf8_size)
        return false;

    const auto binder_type = reader.ReadU32();
    const auto binder_flags = reader.ReadU32();
    const auto binder_value = reader.ReadU64();
    const auto binder_cookie = reader.ReadU64();
    const auto binder_stability = reader.ReadU32();
    // Root surfaces currently have no parent. Reject non-null parents rather
    // than returning a layer that silently loses its requested hierarchy.
    if (!binder_type || !binder_flags || !binder_value || !binder_cookie ||
        !binder_stability || *binder_type.value != kernel::binder_object_type ||
        *binder_value.value != 0 || *binder_cookie.value != 0)
        return false;

    const auto metadata_present = reader.ReadU32();
    if (!metadata_present || *metadata_present.value != 1) return false;
    const auto metadata_count = reader.ReadI32();
    if (!metadata_count || *metadata_count.value < 0 || *metadata_count.value > 256)
        return false;
    std::set<uint32_t> metadata_keys;
    for (int32_t index = 0; index < *metadata_count.value; ++index) {
        const auto key = reader.ReadU32();
        const auto byte_count = reader.ReadI32();
        if (!key || !byte_count || *byte_count.value < 0 ||
            *byte_count.value > 65536 || !metadata_keys.insert(*key.value).second ||
            !reader.Skip(static_cast<size_t>(*byte_count.value)))
            return false;
        const size_t padding = (4 - (static_cast<size_t>(*byte_count.value) & 3)) & 3;
        if (!reader.Skip(padding)) return false;
    }
    if (reader.Remaining() != 0) return false;
    return true;
}

} // namespace

bool SurfaceComposerCreateClient(ParcelReader& reader, ParcelWriter& writer,
                                 std::vector<std::byte>& result,
                                 uint32_t connection_handle, uint32_t caller_pid,
                                 BuiltinReplyContext& context,
                                 BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    static_cast<void>(connection_handle);
    if (reader.Remaining() != 0) return false;
    return context.CreateSurfaceComposerClient(caller_pid, result, metadata);
}

bool SurfaceComposerCreateDisplayEventConnection(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t connection_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    if (!connection_handle) return false;
    const auto event_registration = reader.ReadI32();
    if (!event_registration || reader.Remaining() < sizeof(kernel::FlatBinderObject64))
        return false;

    const auto display_event_handle = context.CreateDisplayEventConnection(caller_pid);
    if (!display_event_handle) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    const auto object_offset = writer.WriteBinderHandle(display_event_handle);
    metadata.data_size = result.size();
    metadata.offsets_size = sizeof(uint64_t);
    metadata.offsets_offset = result.size();
    writer.WriteU64(object_offset);
    metadata.ancillary.clear();
    return true;
}

bool DisplayEventConnectionRequestVsyncChannel(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(reader);
    if (!related_handle) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    // The generated AIDL reply writes the nullable BitTube parcelable marker
    // before its two file descriptors and Binder object metadata.
    writer.WriteU32(1);
    return context.CreateDisplayEventChannel(caller_pid, related_handle, result,
                                             metadata);
}

bool DisplayEventConnectionSetEventRegistration(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    const auto rate = reader.ReadI32();
    if (!rate || *rate.value < 0) return false;
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool DisplayEventConnectionRequestNextVsync(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    static_cast<void>(result);
    static_cast<void>(metadata);
    if (reader.Remaining() != 0) return false;
    return context.RequestNextVsync(caller_pid, related_handle);
}

bool DisplayEventConnectionGetVsyncTimeline(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(reader);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    constexpr int64_t frame_interval = 16'666'667;
    const int64_t now = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    writer.WriteU32(0);
    writer.WriteI64(frame_interval);
    writer.WriteU32(0); // preferred timeline index
    writer.WriteU32(1); // timeline count
    writer.WriteI64(1); // vsync id
    writer.WriteI64(now + frame_interval);
    writer.WriteI64(now + frame_interval);
    metadata.data_size = result.size();
    return true;
}

bool DisplayEventConnectionGetSchedulingPolicy(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(reader);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    writer.WriteU32(0);
    writer.WriteU32(0); // SchedulingPolicy.policy
    writer.WriteU32(0); // SchedulingPolicy.priority
    metadata.data_size = result.size();
    return true;
}

bool SurfaceComposerClientCreateLayer(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    if (!related_handle) return false;
    std::string name;
    if (!read_surface_request(reader, name)) return false;
    return context.CreateSurfaceComposerLayer(caller_pid, related_handle, name,
                                              result, metadata);
}

bool SurfaceLayerInterfaceTokenOnly(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    // The dispatcher answers interface/ping transactions above this table,
    // so any code reaching the layer handler is rejected.
    static_cast<void>(reader);
    static_cast<void>(writer);
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    static_cast<void>(metadata);
    return false;
}

} // namespace winand::ipc::binder
