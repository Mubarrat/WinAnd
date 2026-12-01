#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::devtools {

// Explicit build-machine -> local mapping. Match a complete path component,
// never just a filename (different translation units can share a basename).
class SourcePaths {
public:
    void Add(std::wstring from, std::wstring to) {
        from = Normalize(std::move(from)); to = Normalize(std::move(to));
        if (!from.empty() && !to.empty()) rules_.emplace_back(std::move(from), std::move(to));
    }
    static std::wstring Normalize(std::wstring path) {
        std::replace(path.begin(), path.end(), L'\\', L'/');
        std::wstring result;
        for (auto c : path) if (c != L'/' || result.empty() || result.back() != L'/' || result.size() == 1) result += c;
        while (result.size() > 1 && result.back() == L'/') result.pop_back();
        return result;
    }
    static bool Equal(std::wstring_view a, std::wstring_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) if (std::towlower(a[i]) != std::towlower(b[i])) return false;
        return true;
    }
    std::wstring Map(const std::wstring& path, bool reverse = false) const {
        const auto normalized = Normalize(path);
        size_t length = 0; std::wstring result = normalized; bool ambiguous = false;
        for (const auto& [source, target] : rules_) {
            const auto& from = reverse ? target : source;
            const auto& to = reverse ? source : target;
            if (from.size() < length || from.size() > normalized.size() ||
                !Equal(std::wstring_view(normalized).substr(0, from.size()), from) ||
                (normalized.size() > from.size() && normalized[from.size()] != L'/' && from.back() != L'/')) continue;
            const auto candidate = to + (normalized.size() > from.size() && normalized[from.size()] != L'/' ? L"/" : L"") + normalized.substr(from.size());
            if (length == from.size()) { if (!Equal(candidate,result)) ambiguous = true; continue; }
            length = from.size(); result = candidate; ambiguous = false;
        }
        return ambiguous ? std::wstring{} : result;
    }
    std::optional<std::wstring> Existing(const std::wstring& path) const {
        if (path.empty() || path.find(L'\0') != path.npos) return {};
        std::error_code ec;
        auto candidate = std::filesystem::path(Map(path));
        if (!candidate.is_absolute() || !std::filesystem::is_regular_file(candidate, ec)) return {};
        auto canonical = std::filesystem::weakly_canonical(candidate, ec);
        return ec ? candidate.lexically_normal().wstring() : canonical.wstring();
    }
private:
    std::vector<std::pair<std::wstring,std::wstring>> rules_;
};

} // namespace winand::devtools
