#include "winand/binder/services/activity_client_controller.hpp"

namespace winand::ipc::binder {

bool BuiltinActivityClientController::HandleRaw(uint32_t code, ParcelReader& reader,
                                                ParcelWriter& writer) {
    static_cast<void>(reader);
    if (code != 48) return false; // setTaskDescription
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

} // namespace winand::ipc::binder
