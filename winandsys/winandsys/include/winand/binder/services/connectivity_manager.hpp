#pragma once

#include "winand/binder/aidl_service.hpp"

namespace winand::ipc::binder {

class BuiltinConnectivityManager final : public AidlService<
    BuiltinConnectivityManager, "android.net.IConnectivityManager"> {};

} // namespace winand::ipc::binder
