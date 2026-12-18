#include "native_preparation.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

namespace winand::cli {
namespace {

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r");
    if (first == value.npos) return {};
    value.remove_prefix(first);
    const auto last = value.find_last_not_of(" \t\r");
    value.remove_suffix(value.size() - last - 1);
    return value;
}

std::optional<uint64_t> parse_number_field(std::string_view line,
                                           std::string_view key,
                                           int base) {
    const auto at = line.find(key);
    if (at == line.npos) return {};
    auto token = trim(line.substr(at + key.size()));
    if (token.starts_with("0x") || token.starts_with("0X")) token.remove_prefix(2);
    const auto end = token.find_first_of(" \t)");
    if (end != token.npos) token = token.substr(0, end);
    if (token.empty()) throw std::runtime_error("Empty ELF symbol field");
    uint64_t value = 0;
    const auto [parsed_end, error] = std::from_chars(
        token.data(), token.data() + token.size(), value, base);
    if (error != std::errc{} || parsed_end != token.data() + token.size())
        throw std::runtime_error("Invalid ELF symbol field");
    return value;
}

std::string section_identity(std::string_view line) {
    const auto at = line.find("Section:");
    if (at == line.npos) return {};
    auto token = trim(line.substr(at + std::string_view("Section:").size()));
    const auto open = token.find('(');
    if (open == token.npos) return {};
    const auto close = token.find(')', open + 1);
    if (close == token.npos || trim(token.substr(0, open)).empty()) return {};
    return std::string(trim(token.substr(open + 1, close - open - 1)));
}

bool executable_text_section(std::string_view line) {
    const auto at = line.find("Section:");
    if (at == line.npos) return false;
    const auto token = trim(line.substr(at + std::string_view("Section:").size()));
    const auto end = token.find_first_of(" \t(");
    const auto name = token.substr(0, end);
    return name == ".text" || name.starts_with(".text.");
}

struct SymbolRecord {
    uint64_t value = 0;
    uint64_t size = 0;
    std::string section;
    bool local = false;
    bool function = false;
    bool no_type = false;
};

std::vector<SymbolRecord> parse_symbols(std::string_view text) {
    std::vector<SymbolRecord> symbols;
    bool in_symbol = false;
    bool local = false;
    bool function = false;
    bool no_type = false;
    bool executable = false;
    std::optional<uint64_t> value;
    std::optional<uint64_t> size;
    std::string section;

    const auto finish = [&] {
        if (in_symbol && executable && value && !section.empty())
            symbols.push_back({*value, size.value_or(0), section,
                local, function, no_type});
        in_symbol = false;
        local = function = no_type = executable = false;
        value.reset();
        size.reset();
        section.clear();
    };

    std::istringstream lines{std::string(text)};
    for (std::string storage; std::getline(lines, storage);) {
        const std::string_view line(storage);
        if (line.find("Symbol {") != line.npos) {
            finish();
            in_symbol = true;
            continue;
        }
        if (!in_symbol) continue;
        if (line.find("Binding: Local") != line.npos) local = true;
        if (line.find("Type: Function") != line.npos) function = true;
        if (line.find("Type: None") != line.npos) no_type = true;
        if (line.find("Section:") != line.npos) {
            executable = executable_text_section(line);
            if (executable) section = section_identity(line);
        }
        if (const auto parsed = parse_number_field(line, "Value:", 16)) value = *parsed;
        if (const auto parsed = parse_number_field(line, "Size:", 10)) size = *parsed;
        if (line.find('}') != line.npos) finish();
    }
    finish();
    return symbols;
}

void append_unwind_ranges(std::string_view text, ElfFunctionRanges& ranges) {
    std::optional<uint64_t> start;
    std::istringstream lines{std::string(text)};
    for (std::string storage; std::getline(lines, storage);) {
        const std::string_view line(storage);
        constexpr std::string_view start_key = "initial_location:";
        constexpr std::string_view range_key = "address_range:";
        if (line.find(start_key) != line.npos) {
            start = parse_number_field(line, start_key, 16);
            if (!start) throw std::runtime_error("Empty ELF unwind function start");
            continue;
        }
        if (!start || line.find(range_key) == line.npos) continue;
        const auto length = parse_number_field(line, range_key, 16);
        if (!length) throw std::runtime_error("Empty ELF unwind function range");
        if (*length) {
            if (*length > std::numeric_limits<uint64_t>::max() - *start)
                throw std::runtime_error("ELF unwind function range overflows");
            ranges.emplace_back(*start, *start + *length);
        }
        start.reset();
    }
}

bool covered_by(const ElfFunctionRanges& ranges, uint64_t address) {
    const auto after = std::upper_bound(ranges.begin(), ranges.end(), address,
        [](uint64_t value, const auto& range) { return value < range.first; });
    if (after == ranges.begin()) return false;
    const auto& candidate = *std::prev(after);
    return address >= candidate.first && address < candidate.second;
}

} // namespace

ElfFunctionRanges ParseElfFunctionRanges(std::string_view unwind_output,
                                         std::string_view symbol_output) {
    ElfFunctionRanges ranges;
    append_unwind_ranges(unwind_output, ranges);
    const auto symbols = parse_symbols(symbol_output);
    for (const auto& symbol : symbols) {
        if (!symbol.function || !symbol.size ||
            symbol.size > std::numeric_limits<uint64_t>::max() - symbol.value)
            continue;
        ranges.emplace_back(symbol.value, symbol.value + symbol.size);
    }

    std::vector<SymbolRecord> ordered;
    for (const auto& symbol : symbols) ordered.push_back(symbol);
    std::ranges::sort(ordered, [](const SymbolRecord& left,
                                  const SymbolRecord& right) {
        return std::tie(left.section, left.value) <
            std::tie(right.section, right.value);
    });
    for (size_t index = 0; index < ordered.size(); ++index) {
        const auto& symbol = ordered[index];
        if (!symbol.local || !symbol.no_type || symbol.function || symbol.size ||
            covered_by(ranges, symbol.value))
            continue;
        size_t next = index + 1;
        while (next < ordered.size() && ordered[next].section == symbol.section &&
               ordered[next].value <= symbol.value)
            ++next;
        if (next == ordered.size() || ordered[next].section != symbol.section ||
            ordered[next].value <= symbol.value)
            continue;
        ranges.emplace_back(symbol.value, ordered[next].value);
    }

    std::ranges::sort(ranges);
    ElfFunctionRanges merged;
    for (const auto& range : ranges) {
        if (range.first >= range.second) continue;
        if (!merged.empty() && range.first < merged.back().second) {
            merged.back().second = (std::max)(merged.back().second, range.second);
        } else {
            merged.push_back(range);
        }
    }
    return merged;
}

} // namespace winand::cli
