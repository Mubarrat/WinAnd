#include "winand/binder/services/surface_composer.hpp"

#include "winand/binder/commands.hpp"

#include <chrono>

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

} // namespace winand::ipc::binder
