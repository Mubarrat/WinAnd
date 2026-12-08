#include "winand/binder/services/locale_manager.hpp"

#include <array>
#include <windows.h>

namespace winand::ipc::binder {

LocaleListValue BuiltinLocaleManager::Handle(GetApplicationLocales,
                                             std::u16string_view package_name,
                                             int32_t user_id) {
    static_cast<void>(package_name);
    static_cast<void>(user_id);
    // App-specific locales are empty until WinAnd has a persisted locale store.
    return {std::string_view{}};
}

LocaleListValue BuiltinLocaleManager::Handle(GetSystemLocales) {
    wchar_t locale_name[LOCALE_NAME_MAX_LENGTH]{};
    if (!GetUserDefaultLocaleName(locale_name, LOCALE_NAME_MAX_LENGTH))
        return {"en-US"};

    thread_local std::array<char, LOCALE_NAME_MAX_LENGTH * 4> language_tags{};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, locale_name,
        -1, language_tags.data(), static_cast<int>(language_tags.size()), nullptr, nullptr);
    if (size <= 1) return {"en-US"};
    return {std::string_view(language_tags.data(), static_cast<size_t>(size - 1))};
}

} // namespace winand::ipc::binder
