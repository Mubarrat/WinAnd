#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <set>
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
    void AddRoot(const std::filesystem::path& root) {
        std::error_code ec;
        if (!root.is_absolute() || !std::filesystem::is_directory(root, ec) || roots_.size() >= 64) return;
        const auto canonical = std::filesystem::weakly_canonical(root, ec);
        if (!ec && std::find(roots_.begin(), roots_.end(), canonical) == roots_.end()) roots_.push_back(canonical);
    }
    // Suffix lookup is only a candidate generator. The symbol provider must
    // check the original source checksum before accepting a relocated file.
    std::vector<std::wstring> Candidates(const std::wstring& recorded) const {
        const auto normalized = Normalize(recorded);
        if (normalized.empty() || normalized.find(L'\0') != normalized.npos) return {};
        std::vector<std::wstring> parts;
        size_t cursor = 0;
        while (cursor < normalized.size()) {
            const auto end = normalized.find(L'/', cursor);
            const auto part = normalized.substr(cursor, end == normalized.npos ? end : end - cursor);
            if (part == L"..") return {}; // Never escape a configured root.
            if (!part.empty() && part != L"." && part.find(L':') == part.npos) parts.push_back(part);
            if (end == normalized.npos) break;
            cursor = end + 1;
        }
        if (parts.empty() || parts.size() > 128) return {};
        std::set<std::wstring> matches;
        for (const auto& root : roots_) {
            std::filesystem::path suffix;
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                suffix = suffix.empty() ? std::filesystem::path(*it) : std::filesystem::path(*it) / suffix;
                std::error_code ec;
                auto path = root / suffix;
                if (!std::filesystem::is_regular_file(path, ec)) continue;
                path = std::filesystem::weakly_canonical(path, ec);
                if (ec) continue;
                const auto relative = path.lexically_relative(root);
                if (relative.empty() || relative.is_absolute() || *relative.begin() == L"..") continue;
                matches.insert(path.wstring());
                if (matches.size() >= 128) return {}; // Fail closed on an excessively broad search.
            }
        }
        return {matches.begin(), matches.end()};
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
    std::vector<std::filesystem::path> roots_;
};

} // namespace winand::devtools
