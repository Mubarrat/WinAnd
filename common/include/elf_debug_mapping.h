#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace winand::debug_mapping {

// Versioned ASCII transport. UTF-8 host paths are hex-encoded so an ANSI
// OutputDebugString event does not lose Unicode filenames.
inline constexpr std::string_view prefix = "WINAND_ELF_V1 ";
struct Mapping { bool load; uint64_t base, size; std::string path; };
inline std::string Hex(uint64_t value) {
    char buffer[16]; const auto result = std::to_chars(buffer,buffer+sizeof(buffer),value,16);
    return {buffer,result.ptr};
}
inline std::string Load(uint64_t base, uint64_t size, std::string_view path) {
    if (!base || !size || size > UINT64_MAX - base || path.empty() || path.size() > 8192 || path.find('\0') != path.npos) return {};
    std::string result = std::string(prefix) + "L " + Hex(base) + " " + Hex(size) + " ";
    constexpr std::string_view digits = "0123456789abcdef";
    for (unsigned char c : path) { result += digits[c >> 4]; result += digits[c & 15]; }
    return result;
}
inline std::string Unload(uint64_t base) { return std::string(prefix) + "U " + Hex(base); }
inline std::optional<Mapping> Parse(std::string_view text) {
    if (!text.starts_with(prefix) || text.size() > 16500) return {};
    text.remove_prefix(prefix.size());
    const bool load = text.starts_with("L ");
    if (!load && !text.starts_with("U ")) return {};
    text.remove_prefix(2);
    const auto number = [](std::string_view value) -> std::optional<uint64_t> {
        uint64_t n = 0; const auto result = std::from_chars(value.data(),value.data()+value.size(),n,16);
        if (result.ec != std::errc{} || result.ptr != value.data()+value.size() || !n) return {};
        return n;
    };
    const auto split = text.find(' ');
    const auto base = number(text.substr(0,split));
    if (!base) return {};
    if (!load) return split == text.npos ? std::optional<Mapping>{{false,*base,0,{}}} : std::nullopt;
    if (split == text.npos) return {};
    text.remove_prefix(split+1);
    const auto next = text.find(' ');
    const auto size = number(text.substr(0,next));
    if (!size || *size > UINT64_MAX - *base || next == text.npos) return {};
    text.remove_prefix(next+1);
    if (text.empty() || text.size()%2 || text.size() > 16384) return {};
    std::string path;
    for (size_t i = 0; i < text.size(); i += 2) {
        unsigned c = 0; const auto result = std::from_chars(text.data()+i,text.data()+i+2,c,16);
        if (result.ec != std::errc{} || result.ptr != text.data()+i+2 || !c) return {};
        path += static_cast<char>(c);
    }
    return Mapping{true,*base,*size,std::move(path)};
}

} // namespace winand::debug_mapping
