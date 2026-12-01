#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <map>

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

enum class PdbTypeKind { Scalar, Pointer, Array, Aggregate };
struct PdbField { std::string name; uint32_t type; uint64_t offset; };
struct PdbType {
    PdbTypeKind kind = PdbTypeKind::Scalar;
    uint64_t size = 0;
    uint32_t element = 0; // CodeView index, never a DbgHelp type ID
    std::string name;
    std::vector<PdbField> fields;
};

struct PdbSourceLine {
    std::string file;
    uint32_t line = 0;
    uint8_t checksum_kind = 0;
    std::vector<uint8_t> checksum;
};

class PdbLocations {
public:
    static PdbLocations Read(const std::filesystem::path& path,
                             const std::array<uint8_t,16>& guid, uint32_t age);
    std::vector<PdbLocalLocation> At(uint16_t section, uint32_t offset) const;
    std::optional<PdbType> Type(uint32_t index) const;
    std::optional<PdbSourceLine> LineAt(uint16_t section, uint32_t offset) const;
    struct LineAddress { uint16_t section; uint32_t offset; PdbSourceLine source; };
    std::vector<LineAddress> Addresses(std::string_view filename, uint32_t line) const;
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
    void ReadTypes(const std::string& bytes);
    std::optional<PdbType> Type(uint32_t index, unsigned depth) const;
    bool ReadFields(uint32_t index, std::vector<PdbField>& fields, unsigned depth) const;
    struct LineRange { uint16_t section; uint32_t start, length, source, line; };
    std::vector<PdbSourceLine> sources_;
    std::vector<LineRange> lines_;
    std::vector<uint64_t> maximum_line_ends_;
    void ReadLines(std::string_view bytes, std::string_view names);
    uint32_t first_type_ = 0;
    std::vector<std::string> types_;
    std::map<std::string, uint32_t, std::less<>> definitions_;

};

} // namespace winand::devtools
