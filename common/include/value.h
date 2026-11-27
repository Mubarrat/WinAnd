#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace winand {

struct Value {
    using PathSpan = std::span<const std::wstring_view>;
    using PathInit = std::initializer_list<std::wstring_view>;

    using Object = std::map<std::wstring, Value, std::less<>>;
    using Array = std::vector<Value>;
    std::variant<std::nullptr_t, bool, double, std::wstring, Object, Array> data;

    const Value* lookup(PathSpan path) const;
    const Value* lookup(PathInit path) const;

    static Value deserializeJson(std::wstring_view text);
    static Value deserializeJsonc(std::wstring_view text);
    std::wstring serialize(std::uint8_t indent = 2) const;

    std::optional<std::wstring> string(PathSpan path) const;
    std::optional<bool> boolean(PathSpan path) const;
    std::optional<double> number(PathSpan path) const;
    std::optional<size_t> array_size(PathSpan path) const;
    std::vector<std::wstring> object_keys(PathSpan path) const;

    // Brace-literal convenience overloads: value.string({L"runtime", L"winandsys"})
    std::optional<std::wstring> string(PathInit path) const;
    std::optional<bool> boolean(PathInit path) const;
    std::optional<double> number(PathInit path) const;
    std::optional<size_t> array_size(PathInit path) const;
    std::vector<std::wstring> object_keys(PathInit path) const;

    Value with_string(PathSpan path, std::wstring value) const;
    Value with_string(PathInit path, std::wstring value) const;
};

} // namespace winand
