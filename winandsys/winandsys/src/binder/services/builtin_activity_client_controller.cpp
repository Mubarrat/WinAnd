#include "winand/binder/services/activity_client_controller.hpp"

namespace winand::ipc::binder {

bool BuiltinActivityClientController::SetTaskDescription(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

} // namespace winand::ipc::binder
