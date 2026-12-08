#include "winand/binder/services/activity_manager.hpp"

#include "winand/binder/aidl.hpp"
#include "winand/binder/commands.hpp"

namespace winand::ipc::binder {
namespace {

constexpr uint32_t get_content_provider = 35;
constexpr uint32_t get_intent_sender = 70;
constexpr uint32_t get_intent_sender_with_feature = 71;
constexpr uint32_t check_permission_for_device = 264;

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

bool write_null_intent_sender(std::vector<std::byte>& result, uint64_t& data_size,
                              uint64_t& offsets_size, uint64_t& offsets_offset) {
    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    const uint64_t object_offset = result.size();
    writer.WriteU32(kernel::binder_object_type);
    writer.WriteU32(0);
    writer.WriteU64(0);
    writer.WriteU64(0);
    writer.WriteU32(0); // Stability for a null Binder object.

    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    append_u64(result, object_offset);
    return true;
}

} // namespace

bool BuiltinActivityManager::ReplyWithController(uint32_t code,
    std::span<const std::byte> parcel, uint32_t related_handle,
    std::vector<std::byte>& result, uint64_t& data_size,
    uint64_t& offsets_size, uint64_t& offsets_offset) {
    static_cast<void>(related_handle);
    result.clear();
    data_size = 0;
    offsets_size = 0;
    offsets_offset = 0;

    ParcelReader reader(parcel);
    if (code == interface_transaction) {
        ParcelWriter writer(result);
        writer.WriteString16("android.app.IActivityManager");
        data_size = result.size();
        return true;
    }
    if (code == ping_transaction) return true;
    if (!reader.VerifyInterfaceToken<"android.app.IActivityManager">()) return false;

    ParcelWriter writer(result);
    switch (code) {
    case get_content_provider: {
        // IActivityManager.getContentProvider takes an IApplicationThread Binder,
        // two strings, user ID, and the stable flag. This host does not yet own
        // an Android system_server or provider registry, so it reports no holder.
        if (!reader.Skip(sizeof(kernel::FlatBinderObject64) + sizeof(uint32_t)) ||
            !reader.ReadString16() || !reader.ReadString16() ||
            !reader.ReadI32() || !reader.ReadU32()) return false;
        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(0); // Null ContentProviderHolder.
        data_size = result.size();
        return true;
    }
    case get_intent_sender:
    case get_intent_sender_with_feature:
        // IntentSender tokens require ActivityManager's pending-intent registry.
        // Until that registry exists, return a correctly marshalled null Binder.
        return write_null_intent_sender(result, data_size, offsets_size, offsets_offset);
    case check_permission_for_device: {
        const auto permission = reader.ReadString16();
        const auto pid = reader.ReadI32();
        const auto uid = reader.ReadI32();
        const auto device_id = reader.ReadI32();
        if (!permission || !pid || !uid || !device_id) return false;

        // Without PackageManager's per-package grant state, the safe Android
        // permission result is DENIED rather than granting a permission by
        // default. System and runtime-granted permission databases are future
        // broker services.
        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(UINT32_MAX); // PackageManager.PERMISSION_DENIED.
        data_size = result.size();
        return true;
    }
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
