#include "winand/binder/services/sensor_server.hpp"

namespace winand::ipc::binder {

bool BuiltinSensorServer::GetSensorList(ParcelReader& reader, ParcelWriter& writer,
                                        std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    if (!reader.ReadString16()) return false;
    writer.WriteU32(0);
    return true;
}

bool BuiltinSensorServer::GetRuntimeSensorList(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    if (!reader.ReadString16() || !reader.ReadI32()) return false;
    writer.WriteU32(0);
    return true;
}

bool BuiltinSensorServer::EnableDataInjection(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0);
    return true;
}

} // namespace winand::ipc::binder
