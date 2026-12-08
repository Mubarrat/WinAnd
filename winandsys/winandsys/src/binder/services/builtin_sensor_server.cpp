#include "winand/binder/services/sensor_server.hpp"

#include "winand/binder/aidl.hpp"

namespace winand::ipc::binder {
namespace {

constexpr uint32_t get_sensor_list = 1;
constexpr uint32_t enable_data_injection = 3;
constexpr uint32_t get_dynamic_sensor_list = 4;
constexpr uint32_t get_runtime_sensor_list = 7;
constexpr uint32_t enable_replay_data_injection = 8;
constexpr uint32_t enable_hal_bypass_replay_data_injection = 9;

bool read_package_name(ParcelReader& reader) {
    return static_cast<bool>(reader.ReadString16());
}

bool reply_with_empty_sensor_list(ParcelReader& reader,
                                  std::vector<std::byte>& result) {
    if (!read_package_name(reader)) return false;

    ParcelWriter writer(result);
    writer.WriteU32(0);
    return true;
}

} // namespace

bool BuiltinSensorServer::Reply(uint32_t code, std::span<const std::byte> parcel,
                                std::vector<std::byte>& result) {
    result.clear();
    ParcelWriter writer(result);

    if (code == interface_transaction) {
        writer.WriteString16(descriptor);
        return true;
    }
    if (code == ping_transaction) return true;

    ParcelReader reader(parcel);
    if (!reader.VerifyInterfaceToken<"android.gui.SensorServer">()) return false;

    switch (code) {
    case get_sensor_list:
    case get_dynamic_sensor_list:
        return reply_with_empty_sensor_list(reader, result);
    case get_runtime_sensor_list: {
        if (!read_package_name(reader) || !reader.ReadI32()) return false;
        writer.WriteU32(0);
        return true;
    }
    case enable_data_injection:
    case enable_replay_data_injection:
    case enable_hal_bypass_replay_data_injection:
        writer.WriteU32(0);
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
