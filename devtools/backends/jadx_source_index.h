#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace winand::devtools {

// Reconstructed sources are opt-in and inspection-only. An index associates
// an original DEX line with generated text; ambiguous mappings are hidden.
class JadxSourceIndex {
public:
    struct Location { std::filesystem::path path; unsigned line; };
    static JadxSourceIndex Read(const std::filesystem::path& path);
    std::optional<Location> Find(const std::wstring& signature,unsigned original) const;
    static std::wstring Source(const std::filesystem::path& path);
private:
    std::map<std::pair<std::wstring,unsigned>,std::optional<Location>> entries_;
};

} // namespace winand::devtools
