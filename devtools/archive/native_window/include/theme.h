#pragma once

#include "window.h"

namespace winand::devtools {

enum class ThemeMode { Light, Dark, HighContrast };
ThemeMode QuerySystemTheme() noexcept;
COLORREF WindowBackground(ThemeMode mode) noexcept;

} // namespace winand::devtools
