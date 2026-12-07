#pragma once

#include <algorithm>
#include <compare>
#include <cstddef>
#include <string_view>

namespace winand::ipc::binder {

template <size_t Size>
struct FixedString {
    char value[Size]{};

    constexpr FixedString(const char (&text)[Size]) {
        std::copy_n(text, Size, value);
    }

    constexpr std::string_view view() const noexcept {
        return {value, Size - 1};
    }

    constexpr auto operator<=>(const FixedString&) const = default;
};

} // namespace winand::ipc::binder
