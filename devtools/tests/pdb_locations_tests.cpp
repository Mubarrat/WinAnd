#include "pdb_locations.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace winand::devtools;

namespace {
uint32_t Number(std::string_view bytes, size_t offset, unsigned width = 4) {
    if (offset > bytes.size() || width > bytes.size()-offset) throw std::runtime_error("Truncated fixture PE");
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) value |= uint32_t(static_cast<unsigned char>(bytes[offset+i])) << (8*i);
    return value;
}

bool ReadFixture(const std::filesystem::path& image, const std::filesystem::path& symbols, bool aggregates) {
    std::ifstream file(image,std::ios::binary | std::ios::ate);
    if (!file || file.tellg() <= 0 || file.tellg() > 32*1024*1024) return false;
    std::string bytes(static_cast<size_t>(file.tellg()),'\0');
    file.seekg(0);
    if (!file.read(bytes.data(),static_cast<std::streamsize>(bytes.size()))) return false;
    const auto pe = Number(bytes,60);
    if (Number(bytes,pe) != 0x4550 || Number(bytes,pe+4,2) != 0x8664) return false;
    const auto count = Number(bytes,pe+6,2), optional = Number(bytes,pe+20,2);
    const auto table = size_t(pe)+24+optional;
    const auto rva = Number(bytes,pe+24+112+6*8), debug_size = Number(bytes,pe+24+112+6*8+4);
    const auto file_offset = [&](uint32_t address) -> size_t {
        for (unsigned i=0;i<count;++i) {
            const auto row=table+i*40;
            const auto start=Number(bytes,row+12), size=Number(bytes,row+16), raw=Number(bytes,row+20);
            if (address>=start && address-start<size) return size_t(raw)+address-start;
        }
        throw std::runtime_error("Unmapped fixture RVA");
    };
    std::array<uint8_t,16> guid{};
    uint32_t age=0;
    if (!rva || debug_size>4096) return false;
    const auto directory=file_offset(rva);
    for (size_t i=0;i+28<=debug_size;i+=28) {
        const auto entry=directory+i;
        if (Number(bytes,entry+12)!=2 || Number(bytes,entry+16)<24) continue;
        const auto raw=Number(bytes,entry+24);
        if (Number(bytes,raw)!=0x53445352 || raw>bytes.size() || bytes.size()-raw<24) continue;
        std::copy_n(reinterpret_cast<const uint8_t*>(bytes.data()+raw+4),16,guid.begin());
        age=Number(bytes,raw+20); break;
    }
    if (!age) return false;
    const auto pdb=PdbLocations::Read(symbols,guid,age);
    auto wrong=guid; wrong[0]^=1;
    bool rejected=false;
    try { (void)PdbLocations::Read(symbols,wrong,age); } catch (const std::runtime_error&) { rejected=true; }
    if (!rejected) return false;
    rejected=false;
    try { (void)PdbLocations::Read(symbols,guid,age+1); } catch (const std::runtime_error&) { rejected=true; }
    if (!rejected) return false;
    // The fixture's x must have a real, live, non-register stack location.
    bool live_x = false, valid_line = false, data = false, numbers = false, pointer = false, watched = false;
    for (unsigned i=0;i<count;++i) {
        const auto row=table+i*40;
        if (!(Number(bytes,row+36)&0x20000000)) continue;
        const auto size=(std::min)(Number(bytes,row+8),uint32_t{1024*1024});
        for (uint32_t pc=0;pc<size;++pc) {
            const auto section = static_cast<uint16_t>(i+1);
            if (const auto line = pdb.LineAt(section,pc); line && line->line && !line->file.empty() &&
                ((line->checksum_kind == 1 && line->checksum.size() == 16) ||
                 (line->checksum_kind == 2 && line->checksum.size() == 20) ||
                 (line->checksum_kind == 3 && line->checksum.size() == 32))) {
                const auto slash = line->file.find_last_of("/\\");
                const auto filename = line->file.substr(slash == line->file.npos ? 0 : slash+1);
                const auto addresses = pdb.Addresses(filename,line->line);
                valid_line |= std::any_of(addresses.begin(),addresses.end(),[&](const auto& entry) {
                    return entry.section == section && entry.offset <= pc && entry.source.file == line->file;
                });
            }
            for (const auto& loc:pdb.At(section,pc)) {
                if (loc.name=="x" && !loc.in_register && (loc.reg==334 || loc.reg==335 || loc.reg==341) &&
                    (loc.type==0x74 || loc.type==0x12)) live_x = true;
                if (!aggregates) continue;
                const auto type = pdb.Type(loc.type);
                if (!type) continue;
                if (loc.name == "data" && type->kind == PdbTypeKind::Aggregate && type->size == 8) {
                    const auto member = [&](const char* name,uint64_t offset) {
                        return std::any_of(type->fields.begin(),type->fields.end(),[&](const auto& f){return f.name==name && f.offset==offset;});
                    };
                    data |= member("first",0) && member("second",4);
                }
                if (loc.name == "numbers" && type->kind == PdbTypeKind::Array && type->size == 12) {
                    const auto element = pdb.Type(type->element); numbers |= element && element->size == 4;
                }
                if (loc.name == "pointer" && type->kind == PdbTypeKind::Pointer && type->size == 8) {
                    const auto element = pdb.Type(type->element); pointer |= element && element->size == 4;
                }
                if (loc.name == "watched" && type->kind == PdbTypeKind::Scalar && type->size == 4) watched = true;
            }
            if (live_x && valid_line && (!aggregates || (data && numbers && pointer && watched))) return true;
        }
    }
    std::cerr << "PDB checks: x=" << live_x << " line=" << valid_line << " data=" << data << " array=" << numbers << " pointer=" << pointer << " volatile=" << watched << '\n';
    return false;
}
} // namespace

int main(int argc,char** argv) {
    try {
        if ((argc==3 || (argc==4 && std::string_view(argv[3])=="--aggregate")) && ReadFixture(argv[1],argv[2],argc==4)) return 0;
        std::cerr << "Expected verified PDB locations, source lines and requested type metadata\n";
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; }
    return 1;
}
