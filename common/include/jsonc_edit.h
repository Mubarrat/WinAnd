#pragma once

#include "value.h"

#include <optional>
#include <string>
#include <string_view>

namespace winand {

// Changes one JSONC value while retaining comments and formatting outside the
// edited span. Missing object members are inserted using the document style.
std::optional<std::wstring> set_jsonc_string_value(
    std::wstring_view document,
    Value::PathSpan path,
    std::wstring_view value,
    std::wstring* error = nullptr);

inline std::optional<std::wstring> set_jsonc_string_value(
    std::wstring_view document,
    Value::PathInit path,
    std::wstring_view value,
    std::wstring* error = nullptr) {
    return set_jsonc_string_value(document, Value::PathSpan(path.begin(), path.size()),
                                  value, error);
}

} // namespace winand
