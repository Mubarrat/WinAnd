#include "winand/binder/services/input_method_manager.hpp"

namespace winand::ipc::binder {
namespace {

constexpr size_t binder_object_size = 24;

} // namespace

// WinAnd currently has no Android soft keyboard. These synchronous AIDL
// calls still need a successful void reply so ViewRootImpl can finish window
// attach.
bool BuiltinInputMethodManager::AddClient(ParcelReader& reader,
                                          ParcelWriter& writer,
                                          std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    // addClient(IInputMethodClient, IRemoteInputConnection, int)
    if (reader.Remaining() < binder_object_size * 2 + sizeof(uint32_t)) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

bool BuiltinInputMethodManager::StartInputOrWindowGainedFocus(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    // startInputOrWindowGainedFocus has binder, scalar and parcelable
    // arguments. EditorInfo and ResultReceiver vary in size, so validate
    // their fixed prefix.
    constexpr size_t fixed_prefix = binder_object_size * 5 + sizeof(uint32_t) * 9;
    if (reader.Remaining() < fixed_prefix) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

} // namespace winand::ipc::binder
