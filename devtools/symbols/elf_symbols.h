#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <span>

namespace winand::devtools {

struct ElfSymbol { uint64_t address, size; std::string name; };
class ElfSymbols {
public:
    static ElfSymbols Parse(std::span<const char> file);
    static ElfSymbols Load(const std::filesystem::path& path);
    std::optional<std::string> Name(uint64_t virtual_address) const;
    std::optional<uint64_t> Address(std::string_view name) const;
    const std::vector<ElfSymbol>& Entries() const noexcept { return symbols_; }
    bool Empty() const noexcept { return symbols_.empty(); }
private:
    std::vector<ElfSymbol> symbols_;
};

} // namespace winand::devtools
