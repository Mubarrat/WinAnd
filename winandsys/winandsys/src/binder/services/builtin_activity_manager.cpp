#include "winand/binder/services/activity_manager.hpp"

#include "winand/binder/commands.hpp"

namespace winand::ipc::binder {
namespace {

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

} // namespace

bool BuiltinActivityManager::RegisterReceiverWithFeature(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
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
    return true;
}

bool BuiltinActivityManager::GetContentProvider(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    // IActivityManager.getContentProvider takes an IApplicationThread Binder,
    // two strings, user ID, and the stable flag. This host does not yet own
    // an Android system_server or provider registry, so it reports no holder.
    if (!reader.Skip(sizeof(kernel::FlatBinderObject64) + sizeof(uint32_t)) ||
        !reader.ReadString16() || !reader.ReadString16() ||
        !reader.ReadI32() || !reader.ReadU32()) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(0); // Null ContentProviderHolder.
    return true;
}

bool BuiltinActivityManager::GetIntentSender(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    // IntentSender tokens require ActivityManager's pending-intent registry.
    // Until that registry exists, return a correctly marshalled null Binder.
    writer.WriteU32(0); // AIDL no-exception marker.
    binder_offsets.push_back(writer.WriteNullBinder());
    return true;
}

bool BuiltinActivityManager::GetHistoricalProcessExitReasons(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    // This host has no Android process-history database. Return an empty
    // AOSP ParceledListSlice instead of failing the Binder transaction.
    const auto package_name = reader.ReadNullableString16();
    const auto pid = reader.ReadI32();
    const auto max_count = reader.ReadI32();
    const auto user_id = reader.ReadI32();
    if (!package_name || !pid || !max_count || !user_id) return false;

    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(0); // ParceledListSlice with zero elements.
    return true;
}

bool BuiltinActivityManager::CheckPermissionForDevice(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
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
    return true;
}

} // namespace winand::ipc::binder
