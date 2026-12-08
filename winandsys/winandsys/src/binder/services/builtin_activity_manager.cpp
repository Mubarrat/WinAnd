#include "winand/binder/services/activity_manager.hpp"

#include "winand/binder/aidl.hpp"
#include "winand/binder/commands.hpp"

namespace winand::ipc::binder {
namespace {

constexpr uint32_t get_content_provider = 35;
constexpr uint32_t get_intent_sender = 70;
constexpr uint32_t get_intent_sender_with_feature = 71;
constexpr uint32_t get_historical_process_exit_reasons = 235;
constexpr uint32_t check_permission_for_device = 264;
constexpr uint32_t register_receiver_with_feature = 22;

bool ReadNullBinderObject(ParcelReader& reader) {
    const auto type = reader.ReadU32();
    const auto flags = reader.ReadU32();
    const auto target = reader.ReadU64();
    const auto cookie = reader.ReadU64();
    return type && flags && target && cookie &&
           (*type.value == kernel::binder_object_type ||
            *type.value == kernel::handle_object_type) &&
           *flags.value == 0 && *target.value == 0 && *cookie.value == 0;
}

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
    case register_receiver_with_feature: {
        // BroadcastStickyCache uses this API with a null IIntentReceiver to
        // query for an existing sticky Intent. WinAnd has no system broadcast
        // registry, so a null Intent is the correct result for that query.
        // Real receiver registration needs broker-owned callback routing and
        // remains unsupported.
        if (!reader.Skip(sizeof(kernel::FlatBinderObject64)) ||
            !reader.ReadString16() || !reader.ReadNullableString16() ||
            !reader.ReadNullableString16() || !ReadNullBinderObject(reader)) {
            return false;
        }
        const auto filter_present = reader.ReadU32();
        if (!filter_present || *filter_present.value > 1 ||
            reader.Remaining() < 3 * sizeof(uint32_t)) {
            return false;
        }

        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(0); // No sticky Intent is registered in this runtime.
        data_size = result.size();
        return true;
    }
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
    case get_historical_process_exit_reasons: {
        // This host has no Android process-history database. Return an empty
        // AOSP ParceledListSlice instead of failing the Binder transaction.
        const auto package_name = reader.ReadNullableString16();
        const auto pid = reader.ReadI32();
        const auto max_count = reader.ReadI32();
        const auto user_id = reader.ReadI32();
        if (!package_name || !pid || !max_count || !user_id) return false;

        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(0); // ParceledListSlice with zero elements.
        data_size = result.size();
        return true;
    }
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
