#include "winand/binder/services/window_manager.hpp"

#include "winand/binder/commands.hpp"

namespace winand::ipc::binder {

void BuiltinWindowManager::Handle(HideTransientBars, int32_t display_id) {
    static_cast<void>(display_id);
}

void BuiltinWindowManager::Handle(SetRecentsVisibility, bool visible) {
    static_cast<void>(visible);
}

bool BuiltinWindowManager::Handle(HasNavigationBar, int32_t display_id) {
    static_cast<void>(display_id);
    return false;
}

bool BuiltinWindowManager::ReplyWithController(
    uint32_t code, std::span<const std::byte> parcel, uint32_t session_handle,
    std::vector<std::byte>& result, uint64_t& data_size, uint64_t& offsets_size,
    uint64_t& offsets_offset) {
    data_size = 0;
    offsets_size = 0;
    offsets_offset = 0;
    if (code != 4) {
        const bool replied = Reply(code, parcel, result);
        if (replied) data_size = result.size();
        return replied;
    }
    if (!session_handle) return false;

    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.view.IWindowManager">())
        return false;

    const auto type = reader.ReadU32();
    const auto flags = reader.ReadU32();
    const auto binder = reader.ReadU64();
    const auto cookie = reader.ReadU64();
    if (!type || !flags || !binder || !cookie ||
        (*type.value != kernel::binder_object_type &&
         *type.value != kernel::handle_object_type) ||
        (*flags.value & ~kernel::flat_binder_flag_valid_mask) != 0 ||
        !*binder.value) {
        return false;
    }

    result.clear();
    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    const auto object_offset = writer.WriteBinderHandle(session_handle);

    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    writer.WriteU64(object_offset);
    return true;
}

} // namespace winand::ipc::binder
