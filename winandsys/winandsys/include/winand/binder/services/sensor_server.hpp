#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

// The host currently has no Android sensor devices. This legacy native Binder
// interface therefore exposes empty sensor lists and disabled injection.
class BuiltinSensorServer final : public AidlService<
    BuiltinSensorServer, "android.gui.SensorServer"> {
public:
    static bool GetSensorList(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool GetRuntimeSensorList(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool EnableDataInjection(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<1, &BuiltinSensorServer::GetSensorList>,
        raw_method<4, &BuiltinSensorServer::GetSensorList>,
        raw_method<7, &BuiltinSensorServer::GetRuntimeSensorList>,
        raw_method<3, &BuiltinSensorServer::EnableDataInjection>,
        raw_method<8, &BuiltinSensorServer::EnableDataInjection>,
        raw_method<9, &BuiltinSensorServer::EnableDataInjection>>{};
};

} // namespace winand::ipc::binder
