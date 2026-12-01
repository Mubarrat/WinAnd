#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace winand::devtools {

// Direct CodeView location records. Type indices here are PDB indices, NOT
// DbgHelp's session-specific type IDs. Only simple types can be used directly.
struct PdbLocalLocation {
    std::string name;
    uint32_t type = 0;
    uint16_t reg = 0;
    int32_t offset = 0;
    bool in_register = false;
    bool parameter = false;
    unsigned scope_depth = 0;
};

class PdbLocations {
public:
    static PdbLocations Read(const std::filesystem::path& path,
                             const std::array<uint8_t,16>& guid, uint32_t age);
    std::vector<PdbLocalLocation> At(uint16_t section, uint32_t offset) const;
private:
    struct Range {
        uint16_t section;
        uint32_t start, length;
        std::vector<std::pair<uint16_t,uint16_t>> gaps;
        bool Contains(uint16_t segment, uint32_t pc) const;
    };
    struct Location { PdbLocalLocation value; Range range; };
    struct Function { Range range; std::vector<Location> locals; };
    std::vector<Function> functions_;
    std::vector<uint64_t> maximum_ends_;
    void ReadModule(const std::string& bytes);
};

} // namespace winand::devtools
