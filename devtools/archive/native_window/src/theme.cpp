#include "theme.h"

namespace winand::devtools {

ThemeMode QuerySystemTheme() noexcept {
    HIGHCONTRASTW contrast{sizeof(contrast), 0, nullptr};
    if (::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        return ThemeMode::HighContrast;
    }

    DWORD use_light = 1;
    DWORD size = sizeof(use_light);
    ::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                   L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &use_light, &size);
    return use_light ? ThemeMode::Light : ThemeMode::Dark;
}

COLORREF WindowBackground(ThemeMode mode) noexcept {
    if (mode == ThemeMode::HighContrast) return ::GetSysColor(COLOR_WINDOW);
    return mode == ThemeMode::Dark ? RGB(32, 32, 32) : RGB(243, 243, 243);
}

} // namespace winand::devtools
