#include "elf_symbols.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace winand::devtools {
namespace {
uint64_t Read(std::span<const char> data, uint64_t offset, unsigned size) {
    if (offset > data.size() || size > data.size() - offset) throw std::runtime_error("Truncated ELF symbol file.");
    uint64_t result = 0;
    for (unsigned i = 0; i < size; ++i) result |= uint64_t(static_cast<unsigned char>(data[static_cast<size_t>(offset)+i])) << (i*8);
    return result;
}
std::span<const char> Slice(std::span<const char> data, uint64_t offset, uint64_t size) {
    if (offset > data.size() || size > data.size() - offset) throw std::runtime_error("Invalid ELF section range.");
    return data.subspan(static_cast<size_t>(offset),static_cast<size_t>(size));
}
struct Section { uint64_t type, offset, size, link, stride; };
}

ElfSymbols ElfSymbols::Parse(std::span<const char> file) {
    if (file.size() < 64 || std::string_view(file.data(),4) != "\x7f" "ELF" || file[4] != 2 || file[5] != 1 || Read(file,18,2) != 62)
        throw std::runtime_error("Expected an ELF64 little-endian x86-64 image.");
    const auto table = Read(file,40,8), stride = Read(file,58,2), count = Read(file,60,2);
    ElfSymbols result;
    if (!table || !count) return result; // no section table (or extended numbering)
    if (stride < 64) throw std::runtime_error("Invalid ELF section header size.");
    Slice(file,table,stride*count);
    std::vector<Section> sections;
    for (uint64_t i = 0; i < count; ++i) {
        const auto offset = table + i*stride;
        sections.push_back({Read(file,offset+4,4),Read(file,offset+24,8),Read(file,offset+32,8),Read(file,offset+40,4),Read(file,offset+56,8)});
    }
    for (const auto& section : sections) {
        if (section.type != 2 && section.type != 11) continue; // SYMTAB / DYNSYM
        if (section.link >= sections.size() || section.stride < 24 || section.size % section.stride || section.size / section.stride > 1000000)
            throw std::runtime_error("Invalid ELF symbol table.");
        const auto symbols = Slice(file,section.offset,section.size);
        const auto& strings = sections[static_cast<size_t>(section.link)];
        if (strings.type != 3) throw std::runtime_error("Invalid ELF string table.");
        const auto names = Slice(file,strings.offset,strings.size);
        for (uint64_t offset = 0; offset < symbols.size(); offset += section.stride) {
            const auto info = Read(symbols,offset+4,1), index = Read(symbols,offset+6,2);
            if ((info & 15) != 2 || !index || index >= 0xff00) continue;
            const auto name = Read(symbols,offset,4), address = Read(symbols,offset+8,8), length = Read(symbols,offset+16,8);
            if (!address || name >= names.size() || length > UINT64_MAX-address) continue;
            auto text = std::string_view(names.data()+name,names.size()-name);
            const auto end = text.find('\0');
            if (end == text.npos || !end || end > 8192) continue;
            if (result.symbols_.size() >= 1000000) throw std::runtime_error("ELF symbol index exceeds limit.");
            result.symbols_.push_back({address,length,std::string(text.substr(0,end))});
        }
    }
    std::sort(result.symbols_.begin(),result.symbols_.end(),[](const auto& a,const auto& b) {
        if (a.address != b.address) return a.address < b.address;
        if (a.size != b.size) return a.size < b.size;
        return a.name < b.name;
    });
    return result;
}
ElfSymbols ElfSymbols::Load(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Cannot open ELF symbols.");
    const auto size = file.tellg();
    if (size < 0 || size > std::streamoff(256*1024*1024)) throw std::runtime_error("ELF symbol file exceeds limit.");
    std::vector<char> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(bytes.data(),static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read ELF symbols.");
    return Parse(bytes);
}
std::optional<std::string> ElfSymbols::Name(uint64_t address) const {
    auto found = std::upper_bound(symbols_.begin(),symbols_.end(),address,[](auto pc,const auto& symbol){return pc < symbol.address;});
    // Bound the backward scan: overlapping aliases are common, huge corrupt tables are not useful.
    for (unsigned i = 0; found != symbols_.begin() && i < 128; ++i) {
        --found;
        if (address == found->address || (found->size && address-found->address < found->size)) return found->name;
    }
    return {};
}
std::optional<uint64_t> ElfSymbols::Address(std::string_view name) const {
    std::optional<uint64_t> result;
    for (const auto& symbol : symbols_) if (symbol.name == name) {
        if (result && *result != symbol.address) return {}; // ambiguous overloaded/duplicate symbols
        result = symbol.address;
    }
    return result;
}

} // namespace winand::devtools
