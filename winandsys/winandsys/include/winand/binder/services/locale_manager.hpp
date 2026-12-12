#pragma once

#include "winand/binder/aidl_service.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

struct LocaleListValue final {
    std::string_view language_tags;

    void WriteTo(ParcelWriter& output) const {
        output.WriteU32(1); // Parcelable is present.
        output.WriteString8(language_tags);
    }
};

class BuiltinLocaleManager final
    : public AidlService<BuiltinLocaleManager, "android.app.ILocaleManager"> {
public:
    static LocaleListValue GetApplicationLocales(
        std::u16string_view package_name, int32_t user_id);
    static LocaleListValue GetSystemLocales();

    static constexpr auto methods = std::tuple<
        method<2, &BuiltinLocaleManager::GetApplicationLocales>,
        method<3, &BuiltinLocaleManager::GetSystemLocales>>{};
};

} // namespace winand::ipc::binder
