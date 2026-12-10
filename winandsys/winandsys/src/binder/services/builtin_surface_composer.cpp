#include "winand/binder/services/surface_composer.hpp"

#include "winand/binder/commands.hpp"

#include <Windows.h>

#include <chrono>
#include <set>

namespace winand::ipc::binder {
namespace {

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

bool verify_token(std::span<const std::byte> parcel, uint32_t code,
                  std::u16string_view descriptor) {
    ParcelReader reader(parcel);
    if (descriptor == u"android.gui.ISurfaceComposer")
        return reader.VerifyInterfaceToken<"android.gui.ISurfaceComposer">();
    if (descriptor == u"android.gui.IDisplayEventConnection")
        return reader.VerifyInterfaceToken<"android.gui.IDisplayEventConnection">();
    static_cast<void>(code);
    return false;
}

bool read_surface_request(std::span<const std::byte> parcel,
                          std::string& name) {
    ParcelReader reader(parcel);
    if (!reader.VerifyInterfaceToken<"android.gui.ISurfaceComposerClient">())
        return false;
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

bool BuiltinSurfaceComposer::ReplyWithContext(uint32_t code,
    std::span<const std::byte> parcel, std::vector<std::byte>& result,
    uint32_t connection_handle, uint32_t caller_pid, BuiltinReplyContext& context,
    BuiltinReplyMetadata& metadata) {
    result.clear();
    ParcelWriter writer(result);
    if (code == UINT32_C(0x5f4e5446)) {
        writer.WriteString16("android.gui.ISurfaceComposer");
        metadata.data_size = result.size();
        return true;
    }
    if (code == UINT32_C(0x5f504e47)) return true;
    if (code == 3) {
        if (!verify_token(parcel, code, u"android.gui.ISurfaceComposer")) return false;
        ParcelReader reader(parcel);
        if (!reader.VerifyInterfaceToken<"android.gui.ISurfaceComposer">() ||
            reader.Remaining() != 0) return false;
        return context.CreateSurfaceComposerClient(caller_pid, result, metadata);
    }
    if (code != 2 || !connection_handle ||
        !verify_token(parcel, code, u"android.gui.ISurfaceComposer")) return false;

    ParcelReader reader(parcel);
    if (!reader.VerifyInterfaceToken<"android.gui.ISurfaceComposer">()) return false;
    const auto event_registration = reader.ReadI32();
    if (!event_registration || reader.Remaining() < sizeof(kernel::FlatBinderObject64))
        return false;

    writer.WriteU32(0); // AIDL no-exception marker.
    const uint64_t object_position = result.size();
    writer.WriteU32(kernel::handle_object_type);
    writer.WriteU32(0);
    writer.WriteU64(connection_handle);
    writer.WriteU64(0);
    writer.WriteU32(12); // SYSTEM Binder stability, consumed after the flat object.
    metadata.data_size = result.size();
    metadata.offsets_size = sizeof(uint64_t);
    metadata.offsets_offset = result.size();
    append_u64(result, object_position);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    return true;
}

bool BuiltinDisplayEventConnection::ReplyWithContext(uint32_t code,
    std::span<const std::byte> parcel, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid, BuiltinReplyContext& context,
    BuiltinReplyMetadata& metadata) {
    static_cast<void>(related_handle);
    result.clear();
    ParcelReader reader(parcel);

    if (code == UINT32_C(0x5f4e5446)) {
        ParcelWriter writer(result);
        writer.WriteString16("android.gui.IDisplayEventConnection");
        metadata.data_size = result.size();
        return true;
    }
    if (code == UINT32_C(0x5f504e47)) return true;
    if (!reader.VerifyInterfaceToken<"android.gui.IDisplayEventConnection">()) return false;

    ParcelWriter writer(result);
    if (code == 1) {
        writer.WriteU32(0); // AIDL no-exception marker.
        // The generated AIDL reply writes the nullable BitTube parcelable marker
        // before its two file descriptors and Binder object metadata.
        writer.WriteU32(1);
        if (!context.CreateDisplayEventChannel(caller_pid, result, metadata)) return false;
        return true;
    }
    if (code == 2) {
        const auto rate = reader.ReadI32();
        if (!rate || *rate.value < 0) return false;
        writer.WriteU32(0);
        metadata.data_size = result.size();
        return true;
    }
    if (code == 3) return true; // requestNextVsync is one-way.
    if (code == 4) {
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
    if (code == 5) {
        writer.WriteU32(0);
        writer.WriteU32(0); // SchedulingPolicy.policy
        writer.WriteU32(0); // SchedulingPolicy.priority
        metadata.data_size = result.size();
        return true;
    }
    return false;
}

bool BuiltinSurfaceComposerClient::ReplyWithContext(uint32_t code,
    std::span<const std::byte> parcel, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid, BuiltinReplyContext& context,
    BuiltinReplyMetadata& metadata) {
    result.clear();
    if (code == UINT32_C(0x5f504e47)) return true;
    if (code == UINT32_C(0x5f4e5446)) {
        if (!parcel.empty()) return false;
        ParcelWriter writer(result);
        writer.WriteString16("android.gui.ISurfaceComposerClient");
        metadata.data_size = result.size();
        return true;
    }
    if (code != 1 || !related_handle) return false;
    std::string name;
    if (!read_surface_request(parcel, name)) return false;
    return context.CreateSurfaceComposerLayer(caller_pid, related_handle, name,
        result, metadata);
}

bool BuiltinSurfaceLayer::ReplyWithContext(uint32_t code,
    std::span<const std::byte> parcel, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid, BuiltinReplyContext& context,
    BuiltinReplyMetadata& metadata) {
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    result.clear();
    if (code == UINT32_C(0x5f504e47)) return true;
    if (code != UINT32_C(0x5f4e5446) || !parcel.empty()) return false;
    ParcelWriter writer(result);
    writer.WriteString16("android.Layer.LayerHandle");
    metadata.data_size = result.size();
    return true;
}

} // namespace winand::ipc::binder
