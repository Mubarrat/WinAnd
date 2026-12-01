#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <map>
#include <optional>
#include <utility>

namespace winand::devtools {

// All presentation and evaluation paths use this same selection policy. Keep
// the usable location when debug providers return an incomplete duplicate.
// Distinct live locations are not guessed at: a lexical-scope provider is
// required to distinguish shadowed variables.
template<class Local>
std::vector<Local> SelectLocals(std::vector<Local> input) {
    std::vector<Local> result;
    std::map<std::wstring, size_t> names;
    std::map<std::wstring, bool> ambiguous;
    const auto usable = [](const Local& local) {
        return local.unavailable_reason.empty() && local.value != L"<unavailable>";
    };
    for (auto& local : input) {
        if (local.name.empty()) continue;
        const auto [position, inserted] = names.try_emplace(local.name, result.size());
        if (inserted) { result.push_back(std::move(local)); continue; }
        auto& current = result[position->second];
        if (ambiguous[current.name]) continue;
        if (!usable(current) && usable(local)) { current = std::move(local); continue; }
        if (!usable(local)) continue;
        if (current.module == local.module && current.address == local.address &&
            current.value == local.value && (current.address || current.type == local.type)) {
            if ((!current.type && local.type) || (!current.expandable && local.expandable)) current = std::move(local);
            continue;
        }
        // Do not return a misleading value for two real, distinct locations.
        ambiguous[current.name] = true;
        current.value = L"<unavailable>";
        current.unavailable_reason = L"Ambiguous live locations for this name (shadowed variable)";
        current.address = 0; current.expandable = false; current.pointee = 0;
    }
    return result;
}

} // namespace winand::devtools
