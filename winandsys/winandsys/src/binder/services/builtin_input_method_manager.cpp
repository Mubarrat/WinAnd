#include "winand/binder/services/input_method_manager.hpp"

#include "winand/binder/aidl.hpp"
#include "winand/binder/parcel.hpp"

namespace winand::ipc::binder {
namespace {

constexpr size_t binder_object_size = 24;

bool HasMinimumRequest(uint32_t code, const ParcelReader& reader) {
    if (code == 1) {
        // addClient(IInputMethodClient, IRemoteInputConnection, int)
        return reader.Remaining() >= binder_object_size * 2 + sizeof(uint32_t);
    }
    if (code == 8) {
        // startInputOrWindowGainedFocus has binder, scalar and parcelable arguments.
        // EditorInfo and ResultReceiver vary in size, so validate their fixed prefix.
        constexpr size_t fixed_prefix = binder_object_size * 5 + sizeof(uint32_t) * 9;
        return reader.Remaining() >= fixed_prefix;
    }
    return false;
}

} // namespace

bool BuiltinInputMethodManager::Reply(uint32_t code,
                                      std::span<const std::byte> parcel,
                                      std::vector<std::byte>& result) {
    if (code == interface_transaction) {
        result.clear();
        ParcelWriter writer(result);
        writer.WriteString16("com.android.internal.view.IInputMethodManager");
        return true;
    }
    if (code == ping_transaction) {
        result.clear();
        return true;
    }

    if (code != 1 && code != 8) return false;

    ParcelReader reader(parcel);
    if (!reader.VerifyInterfaceToken<"com.android.internal.view.IInputMethodManager">() ||
        !HasMinimumRequest(code, reader)) {
        return false;
    }

    // WinAnd currently has no Android soft keyboard. These synchronous AIDL calls
    // still need a successful void reply so ViewRootImpl can finish window attach.
    result.clear();
    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

} // namespace winand::ipc::binder
