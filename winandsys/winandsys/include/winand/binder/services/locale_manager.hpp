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

struct GetApplicationLocales : AidlMethod<
    "android.app.ILocaleManager", 2, LocaleListValue,
    std::u16string_view, int32_t> {};

struct GetSystemLocales : AidlMethod<
    "android.app.ILocaleManager", 3, LocaleListValue> {};

class BuiltinLocaleManager final : public AidlService<
    BuiltinLocaleManager,
    "android.app.ILocaleManager",
    GetApplicationLocales,
    GetSystemLocales> {
public:
    static LocaleListValue Handle(GetApplicationLocales,
                                  std::u16string_view package_name,
                                  int32_t user_id);
    static LocaleListValue Handle(GetSystemLocales);
};

} // namespace winand::ipc::binder
