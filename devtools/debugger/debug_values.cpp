#include "debug_values.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <bit>

namespace winand::devtools {
namespace {
constexpr std::wstring_view digits = L"0123456789abcdef";
constexpr std::wstring_view alphabet = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::wstring_view Trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}
std::optional<uint64_t> Unsigned(std::wstring_view text, unsigned radix) {
    if (text.empty()) return {};
    uint64_t result = 0;
    for (auto ch : text) {
        if (ch >= L'A' && ch <= L'F') ch += L'a' - L'A';
        const auto digit = digits.find(ch);
        if (digit >= radix || result > (UINT64_MAX - digit) / radix) return {};
        result = result * radix + digit;
    }
    return result;
}
struct Number { bool negative; uint64_t magnitude; };
std::optional<Number> Integer(std::wstring_view text) {
    text = Trim(text);
    if (text == L"true") return Number{false, 1};
    if (text == L"false") return Number{false, 0};
    bool negative = text.starts_with(L"-");
    if (negative || text.starts_with(L"+")) text.remove_prefix(1);
    unsigned radix = 10;
    if (text.starts_with(L"0x") || text.starts_with(L"0X")) { text.remove_prefix(2); radix = 16; }
    if (auto value = Unsigned(text, radix)) return Number{negative && *value != 0, *value};
    return {};
}
int Compare(Number a, Number b) {
    if (a.negative != b.negative) return a.negative ? -1 : 1;
    const int result = a.magnitude < b.magnitude ? -1 : a.magnitude > b.magnitude ? 1 : 0;
    return a.negative ? -result : result;
}
struct HitRule { std::wstring_view op; uint64_t count; };
std::optional<HitRule> ParseHit(std::wstring_view text) {
    text = Trim(text);
    if (text.empty()) return HitRule{L">=", 0};
    std::wstring_view op = L"==";
    for (auto candidate : {L">=", L"<=", L"==", L"!=", L">", L"<", L"%"}) {
        if (text.starts_with(candidate)) { op = candidate; text.remove_prefix(op.size()); break; }
    }
    if (auto count = Unsigned(Trim(text), 10); count && *count) return HitRule{op, *count};
    return {};
}
bool TestCompare(int order, std::wstring_view op) {
    if (op == L"==") return order == 0;
    if (op == L"!=") return order != 0;
    if (op == L">=") return order >= 0;
    if (op == L"<=") return order <= 0;
    if (op == L">") return order > 0;
    return order < 0;
}
bool IsName(std::wstring_view text) {
    if (text.empty()) return false;
    const auto alpha = [](wchar_t ch) { return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || ch == L'_' || ch == L'$'; };
    return alpha(text.front()) && std::all_of(text.begin(), text.end(), [&](wchar_t ch) { return alpha(ch) || (ch >= L'0' && ch <= L'9'); });
}
}

std::wstring HexAddress(uint64_t address) {
    std::wstring value;
    do { value += digits[address & 15]; address >>= 4; } while (address);
    std::reverse(value.begin(), value.end());
    return L"0x" + value;
}
std::optional<uint64_t> ParseAddress(std::wstring_view text) {
    if (!text.starts_with(L"0x") && !text.starts_with(L"0X")) return {};
    return Unsigned(text.substr(2), 16);
}
std::optional<uint64_t> OffsetAddress(uint64_t base, double offset) {
    constexpr double max_exact = 9007199254740991.0;
    if (!std::isfinite(offset) || offset < -max_exact || offset > max_exact || std::floor(offset) != offset) return {};
    if (offset < 0) {
        const auto delta = static_cast<uint64_t>(-offset);
        if (delta > base) return {};
        return base - delta;
    }
    const auto delta = static_cast<uint64_t>(offset);
    if (delta > UINT64_MAX - base) return {};
    return base + delta;
}
std::wstring EncodeBase64(std::string_view bytes) {
    std::wstring output;
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const unsigned a = static_cast<unsigned char>(bytes[i]);
        const unsigned b = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i+1]) : 0;
        const unsigned c = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i+2]) : 0;
        output += alphabet[a >> 2]; output += alphabet[((a & 3) << 4) | (b >> 4)];
        output += i + 1 < bytes.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : L'=';
        output += i + 2 < bytes.size() ? alphabet[c & 63] : L'=';
    }
    return output;
}
std::optional<std::string> DecodeBase64(std::wstring_view text, size_t limit) {
    if (text.size() % 4 || text.size() / 4 > limit / 3 + 1) return {};
    std::string output;
    for (size_t i = 0; i < text.size(); i += 4) {
        const auto a = alphabet.find(text[i]), b = alphabet.find(text[i+1]);
        const bool pad2 = text[i+2] == L'=', pad3 = text[i+3] == L'=';
        const auto c = pad2 ? 0 : alphabet.find(text[i+2]), d = pad3 ? 0 : alphabet.find(text[i+3]);
        if (a >= 64 || b >= 64 || c >= 64 || d >= 64 || (pad2 && !pad3) || ((pad2 || pad3) && i + 4 != text.size()) || (pad2 && (b & 15)) || (pad3 && !pad2 && (c & 3))) return {};
        output += static_cast<char>((a << 2) | (b >> 4));
        if (!pad2) output += static_cast<char>((b << 4) | (c >> 2));
        if (!pad3) output += static_cast<char>((c << 6) | d);
        if (output.size() > limit) return {};
    }
    return output;
}
std::optional<uint64_t> ParseScalarBits(std::wstring_view text, ScalarKind kind, unsigned bits) {
    if (!bits || bits > 64) return {};
    text = Trim(text);
    if (kind == ScalarKind::Float) {
        if (text.empty() || text.size() > 128 || (bits != 32 && bits != 64)) return {};
        std::string ascii;
        for (auto ch : text) { if (ch > 127) return {}; ascii += static_cast<char>(ch); }
        if (bits == 32) {
            float value = 0; auto result = std::from_chars(ascii.data(),ascii.data()+ascii.size(),value);
            if (result.ec != std::errc{} || result.ptr != ascii.data()+ascii.size()) return {};
            return std::bit_cast<uint32_t>(value);
        }
        double value = 0; auto result = std::from_chars(ascii.data(),ascii.data()+ascii.size(),value);
        if (result.ec != std::errc{} || result.ptr != ascii.data()+ascii.size()) return {};
        return std::bit_cast<uint64_t>(value);
    }
    const auto number = Integer(text);
    if (!number) return {};
    const auto max = bits == 64 ? UINT64_MAX : (1ULL << bits)-1;
    if (kind == ScalarKind::Boolean) return !number->negative && number->magnitude <= 1 ? std::optional<uint64_t>(number->magnitude) : std::nullopt;
    if (kind == ScalarKind::Unsigned) return !number->negative && number->magnitude <= max ? std::optional<uint64_t>(number->magnitude) : std::nullopt;
    const auto sign = 1ULL << (bits-1);
    if (number->negative) return number->magnitude <= sign ? std::optional<uint64_t>((0ULL-number->magnitude)&max) : std::nullopt;
    return number->magnitude < sign ? std::optional<uint64_t>(number->magnitude) : std::nullopt;
}
std::optional<std::wstring> EvaluateValue(std::wstring_view expression, const ValueLookup& lookup) {
    expression = Trim(expression);
    if (auto number = Integer(expression)) return std::wstring(expression);
    if (!IsName(expression)) return {};
    return lookup(expression);
}
std::optional<bool> EvaluateCondition(std::wstring_view expression, const ValueLookup& lookup) {
    expression = Trim(expression);
    if (expression.empty()) return true;
    const auto pos = expression.find_first_of(L"=!<>");
    if (pos == expression.npos) {
        if (auto value = EvaluateValue(expression, lookup)) if (auto number = Integer(*value)) return number->magnitude != 0;
        return {};
    }
    if (pos == 0 && expression.starts_with(L"!") && !expression.starts_with(L"!=")) {
        if (auto value = EvaluateValue(expression.substr(1), lookup)) if (auto number = Integer(*value)) return number->magnitude == 0;
        return {};
    }
    auto op = expression.substr(pos, 1);
    if (pos + 1 < expression.size() && expression[pos+1] == L'=') op = expression.substr(pos, 2);
    if (op == L"=" || op == L"!") return {};
    const auto lhs = EvaluateValue(expression.substr(0, pos), lookup), rhs = EvaluateValue(expression.substr(pos + op.size()), lookup);
    if (!lhs || !rhs) return {};
    const auto a = Integer(*lhs), b = Integer(*rhs);
    if (a && b) return TestCompare(Compare(*a, *b), op);
    return {};
}
bool BreakpointPolicy::Valid() const {
    return condition.size() <= 1024 && hit_condition.size() <= 64 && log_message.size() <= 4096 && ParseHit(hit_condition).has_value();
}
BreakpointPolicy::Decision BreakpointPolicy::Hit(const ValueLookup& lookup) {
    if (hits != UINT64_MAX) ++hits;
    const auto rule = ParseHit(hit_condition);
    if (!rule) return {true, L"Invalid hit condition"};
    if (rule->op == L"%" ? hits % rule->count != 0 : !TestCompare(Compare({false,hits},{false,rule->count}), rule->op)) return {false, {}};
    const auto allowed = EvaluateCondition(condition, lookup);
    if (!allowed) return {true, L"Breakpoint condition could not be evaluated: " + condition};
    if (!*allowed) return {false, {}};
    if (!logpoint) return {true, {}};
    std::wstring output;
    for (size_t i = 0; i < log_message.size();) {
        if (log_message.compare(i,2,L"{{") == 0) { output += L'{'; i += 2; continue; }
        if (log_message.compare(i,2,L"}}") == 0) { output += L'}'; i += 2; continue; }
        if (log_message[i] != L'{') { output += log_message[i++]; continue; }
        const auto end = log_message.find(L'}',i+1);
        if (end == log_message.npos) return {true, L"Unclosed logpoint expression"};
        const auto expression = std::wstring_view(log_message).substr(i+1,end-i-1);
        const auto value = EvaluateValue(expression,lookup);
        output += value ? *value : L"<unavailable>";
        i = end+1;
        if (output.size() > 65536) return {true, L"Logpoint output exceeded limit"};
    }
    return {false, std::move(output)};
}

} // namespace winand::devtools
