#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <optional>
#include <cstdint>

namespace winand::devtools {

struct ValuePathStep {
    enum class Kind { Member, Dereference, Index } kind;
    std::wstring name;
    size_t index = 0;
};
struct ValuePath { std::wstring root; std::vector<ValuePathStep> steps; };

// Read-only inspection syntax. It never invokes operators or target functions.
inline std::optional<ValuePath> ParseValuePath(std::wstring_view expression) {
    if (expression.empty() || expression.size() > 1024) return {};
    const auto skip = [&] { while (!expression.empty() && (expression.front() == L' ' || expression.front() == L'\t')) expression.remove_prefix(1); };
    const auto letter = [](wchar_t c) { return c == L'_' || c == L'$' || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); };
    const auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    const auto identifier = [&]() -> std::wstring {
        skip(); if (expression.empty() || !letter(expression.front())) return {};
        size_t n = 1; while (n < expression.size() && (letter(expression[n]) || digit(expression[n]))) ++n;
        std::wstring result(expression.substr(0,n)); expression.remove_prefix(n); return result;
    };
    skip(); unsigned dereferences = 0;
    while (expression.starts_with(L"*")) { expression.remove_prefix(1); skip(); if (++dereferences > 16) return {}; }
    ValuePath result{identifier(), {}};
    if (result.root.empty()) return {};
    skip();
    while (!expression.empty()) {
        if (result.steps.size() >= 32) return {};
        if (expression.starts_with(L"->")) {
            expression.remove_prefix(2); result.steps.push_back({ValuePathStep::Kind::Dereference,{}});
            auto name = identifier(); if (name.empty()) return {};
            result.steps.push_back({ValuePathStep::Kind::Member,std::move(name)});
        } else if (expression.starts_with(L".")) {
            expression.remove_prefix(1); auto name = identifier(); if (name.empty()) return {};
            result.steps.push_back({ValuePathStep::Kind::Member,std::move(name)});
        } else if (expression.starts_with(L"[")) {
            expression.remove_prefix(1); skip(); size_t index = 0, n = 0;
            while (!expression.empty() && digit(expression.front())) {
                if (++n > 10) return {};
                const auto value = size_t(expression.front() - L'0');
                if (index > (0x7fffffffULL - value) / 10) return {};
                index = index * 10 + value; expression.remove_prefix(1);
            }
            skip(); if (!n || !expression.starts_with(L"]")) return {};
            expression.remove_prefix(1); result.steps.push_back({ValuePathStep::Kind::Index,{},index});
        } else return {};
        skip();
    }
    // Prefix dereference has lower precedence than member/index access in C++.
    while (dereferences--) result.steps.push_back({ValuePathStep::Kind::Dereference,{}});
    return result;
}

} // namespace winand::devtools
