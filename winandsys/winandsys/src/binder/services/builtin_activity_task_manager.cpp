#include "winand/binder/services/activity_task_manager.hpp"

namespace winand::ipc::binder {
namespace {

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

} // namespace

bool BuiltinActivityTaskManager::ReplyWithController(
    uint32_t code, std::span<const std::byte> parcel, uint32_t controller_handle,
    std::vector<std::byte>& result, uint64_t& data_size, uint64_t& offsets_size,
    uint64_t& offsets_offset) {
    if (code != 16) return Base::Reply(code, parcel, result);

    result.clear();
    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.app.IActivityTaskManager">() ||
        !controller_handle) return false;

    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(UINT32_C(0x73682a85)); // BINDER_TYPE_HANDLE.
    writer.WriteU32(0); // Binder flags.
    writer.WriteU64(controller_handle);
    writer.WriteU64(0); // Cookie is unused for a handle object.
    writer.WriteU32(12); // SYSTEM Binder stability.
    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    append_u64(result, sizeof(uint32_t));
    return true;
}

} // namespace winand::ipc::binder
