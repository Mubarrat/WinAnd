#include "winand/binder/services/window_manager.hpp"

#include "winand/binder/commands.hpp"

namespace winand::ipc::binder {
namespace {

void append_u32(std::vector<std::byte>& destination, uint32_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

} // namespace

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
    append_u32(result, 0); // AIDL no-exception marker.
    append_u32(result, kernel::handle_object_type);
    append_u32(result, 0); // Binder flags.
    append_u64(result, session_handle);
    append_u64(result, 0); // Handle objects have no process-local cookie.
    append_u32(result, 12); // SYSTEM Binder stability.

    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    append_u64(result, sizeof(uint32_t));
    return true;
}

} // namespace winand::ipc::binder
