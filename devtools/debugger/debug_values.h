#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace winand::devtools {

std::wstring HexAddress(uint64_t address);
std::optional<uint64_t> ParseAddress(std::wstring_view text);
std::optional<uint64_t> OffsetAddress(uint64_t base, double offset);
std::wstring EncodeBase64(std::string_view bytes);
std::optional<std::string> DecodeBase64(std::wstring_view text, size_t limit);
enum class ScalarKind { Signed, Unsigned, Boolean, Float };
std::optional<uint64_t> ParseScalarBits(std::wstring_view text, ScalarKind kind, unsigned bits);
using ValueLookup = std::function<std::optional<std::wstring>(std::wstring_view)>;
// A deliberately side-effect-free subset: names, numeric/boolean literals and one comparison.
std::optional<bool> EvaluateCondition(std::wstring_view expression, const ValueLookup& lookup);
std::optional<std::wstring> EvaluateValue(std::wstring_view expression, const ValueLookup& lookup);

struct BreakpointPolicy {
    std::wstring condition, hit_condition, log_message;
    uint64_t hits = 0;
    bool logpoint = false;
    bool Valid() const;
    struct Decision { bool stop; std::optional<std::wstring> output; };
    Decision Hit(const ValueLookup& lookup);
};

} // namespace winand::devtools
