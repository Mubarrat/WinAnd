#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

class BuiltinInputMethodManager final : public AidlService<
    BuiltinInputMethodManager, "com.android.internal.view.IInputMethodManager"> {
public:
    static bool AddClient(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool StartInputOrWindowGainedFocus(ParcelReader& reader,
        ParcelWriter& writer, std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<1, &BuiltinInputMethodManager::AddClient>,
        raw_method<8, &BuiltinInputMethodManager::StartInputOrWindowGainedFocus>>{};
};

} // namespace winand::ipc::binder
