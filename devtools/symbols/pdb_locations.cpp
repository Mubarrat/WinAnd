#include "pdb_locations.h"

#include <algorithm>
#include <bit>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string_view>

namespace winand::devtools {
namespace {
using Bytes = std::string_view;

uint32_t Number(Bytes bytes, size_t offset, unsigned width = 4) {
    if (offset > bytes.size() || width > bytes.size() - offset)
        throw std::runtime_error("Truncated PDB record");
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i)
        value |= static_cast<uint32_t>(static_cast<unsigned char>(bytes[offset+i])) << (8*i);
    return value;
}
size_t EndString(Bytes bytes, size_t start) {
    const auto end = bytes.find('\0', start);
    if (end == bytes.npos) throw std::runtime_error("Unterminated PDB name");
    return end;
}
std::string Name(Bytes bytes, size_t start) {
    const auto end = EndString(bytes, start);
    if (end - start > 8192) throw std::runtime_error("PDB name exceeds limit");
    return std::string(bytes.substr(start, end-start));
}

// MSF 7 streams are block lists, not necessarily contiguous on disk.
class Msf {
public:
    explicit Msf(const std::filesystem::path& path) : file_(path, std::ios::binary) {
        if (!file_) throw std::runtime_error("Cannot open PDB");
        file_.seekg(0, std::ios::end);
        const auto length = file_.tellg();
        if (length < 56 || length > 1024LL*1024*1024) throw std::runtime_error("Unsupported PDB size");
        size_ = static_cast<uint64_t>(length);
        const auto header = Read(0,56);
        constexpr std::string_view magic("Microsoft C/C++ MSF 7.00\r\n\x1a" "DS\0\0\0",32);
        if (!Bytes(header).starts_with(magic)) throw std::runtime_error("Unsupported PDB/MSF version");
        block_ = Number(header,32);
        blocks_ = Number(header,40);
        const auto directory_size = Number(header,44);
        const auto map = Number(header,52);
        if (block_ < 512 || block_ > 65536 || !std::has_single_bit(block_) || !blocks_ ||
            uint64_t(blocks_)*block_ > size_ || directory_size > 64*1024*1024 || !directory_size)
            throw std::runtime_error("Invalid MSF layout");
        const auto count = BlockCount(directory_size);
        if (count > block_/4 || map >= blocks_) throw std::runtime_error("Unsupported MSF block map");
        const auto block_map = Read(uint64_t(map)*block_,count*4);
        std::string directory;
        directory.reserve(directory_size);
        for (size_t i = 0; i < count; ++i)
            AppendBlock(directory, Number(block_map,i*4), directory_size);
        const auto streams = Number(directory,0);
        if (streams > 65536 || uint64_t(streams)*4+4 > directory.size()) throw std::runtime_error("Invalid MSF stream count");
        size_t cursor = 4+size_t(streams)*4;
        streams_.reserve(streams);
        for (size_t i = 0; i < streams; ++i) {
            Stream stream{Number(directory,4+i*4),{}};
            if (stream.size != UINT32_MAX) {
                const auto n = BlockCount(stream.size);
                if (cursor > directory.size() || n > (directory.size()-cursor)/4) throw std::runtime_error("Truncated MSF stream directory");
                stream.blocks.reserve(n);
                for (size_t j = 0; j < n; ++j, cursor += 4) {
                    const auto index = Number(directory,cursor);
                    if (index >= blocks_) throw std::runtime_error("Invalid MSF stream block");
                    stream.blocks.push_back(index);
                }
            }
            streams_.push_back(std::move(stream));
        }
    }
    std::string Get(size_t index, size_t limit, size_t prefix = SIZE_MAX) {
        if (index >= streams_.size() || streams_[index].size == UINT32_MAX) throw std::runtime_error("Missing PDB stream");
        const auto& stream = streams_[index];
        if (prefix != SIZE_MAX && prefix > stream.size) throw std::runtime_error("Truncated PDB module stream");
        const auto count = (std::min)(size_t(stream.size),prefix);
        if (count > limit) throw std::runtime_error("PDB stream exceeds limit");
        std::string result;
        result.reserve(count);
        for (const auto block : stream.blocks) {
            if (result.size() == count) break;
            AppendBlock(result,block,count);
        }
        return result;
    }
private:
    struct Stream { uint32_t size; std::vector<uint32_t> blocks; };
    std::ifstream file_;
    uint64_t size_ = 0;
    uint32_t block_ = 0, blocks_ = 0;
    std::vector<Stream> streams_;
    size_t BlockCount(uint32_t size) const { return static_cast<size_t>((uint64_t(size)+block_-1)/block_); }
    std::string Read(uint64_t offset, size_t count) {
        if (offset > size_ || count > size_-offset) throw std::runtime_error("MSF read outside file");
        std::string result(count,'\0');
        file_.seekg(static_cast<std::streamoff>(offset));
        if (count && !file_.read(result.data(),static_cast<std::streamsize>(count))) throw std::runtime_error("Cannot read PDB stream");
        return result;
    }
    void AppendBlock(std::string& out, uint32_t index, size_t limit) {
        if (index >= blocks_ || out.size() > limit) throw std::runtime_error("Invalid MSF block");
        out += Read(uint64_t(index)*block_,(std::min)(size_t(block_),limit-out.size()));
    }
};

uint16_t FrameRegister(uint32_t frame_flags, bool parameter) {
    switch ((frame_flags >> (parameter ? 16 : 14)) & 3) {
    case 1: return 335; // CV_AMD64_RSP
    case 2: return 334; // CV_AMD64_RBP
    case 3: return 341; // CV_AMD64_R13
    default: return 0;
    }
}
} // namespace

bool PdbLocations::Range::Contains(uint16_t segment, uint32_t pc) const {
    if (section != segment || pc < start || pc-start >= length) return false;
    for (const auto& [offset,size] : gaps)
        if (pc-start >= offset && pc-start-offset < size) return false;
    return true;
}

PdbLocations PdbLocations::Read(const std::filesystem::path& path,
                                const std::array<uint8_t,16>& guid, uint32_t age) {
    Msf msf(path);
    const auto info = msf.Get(1,64*1024*1024);
    if (info.size() < 28 || Number(info,8) != age ||
        !std::equal(guid.begin(),guid.end(),reinterpret_cast<const uint8_t*>(info.data()+12)))
        throw std::runtime_error("PDB GUID/age mismatch");
    const auto dbi = msf.Get(3,64*1024*1024);
    if (dbi.size() < 64 || Number(dbi,0) != UINT32_MAX || Number(dbi,58,2) != 0x8664)
        throw std::runtime_error("Unsupported PDB DBI architecture");
    const uint64_t debug_header = 64ULL + Number(dbi,24) + Number(dbi,28) +
        Number(dbi,32) + Number(dbi,36) + Number(dbi,40) + Number(dbi,52);
    const auto debug_size = Number(dbi,48);
    if (debug_header > dbi.size() || debug_size > dbi.size()-debug_header)
        throw std::runtime_error("Truncated PDB optional debug header");
    // OMAP changes section/offset locations. Let DbgHelp handle such images
    // rather than interpreting the untransformed addresses as runtime RVAs.
    for (unsigned index : {3u,4u})
        if (debug_size >= (index+1)*2 && Number(dbi,static_cast<size_t>(debug_header)+index*2,2) != UINT16_MAX)
            throw std::runtime_error("OMAP PDB requires transformed symbol locations");
    const auto length = Number(dbi,24);
    if (length > dbi.size()-64) throw std::runtime_error("Truncated DBI module list");
    const auto modules = Bytes(dbi).substr(64,length);
    PdbLocations result;
    size_t total = 0;
    for (size_t pos = 0; pos < modules.size();) {
        if (modules.size()-pos < 64) throw std::runtime_error("Truncated DBI module header");
        const auto stream = Number(modules,pos+34,2);
        const auto symbols = Number(modules,pos+36);
        const auto end = EndString(modules,EndString(modules,pos+64)+1)+1;
        pos = (end+3)&~size_t(3);
        if (pos > modules.size()) throw std::runtime_error("Invalid DBI module padding");
        if (stream == UINT16_MAX || !symbols) continue;
        if (symbols > 128*1024*1024-total) throw std::runtime_error("PDB local symbol budget exceeded");
        total += symbols;
        result.ReadModule(msf.Get(stream,128*1024*1024,symbols));
    }
    std::sort(result.functions_.begin(),result.functions_.end(),[](const auto& a,const auto& b) {
        return std::pair{a.range.section,a.range.start} < std::pair{b.range.section,b.range.start};
    });
    uint64_t maximum = 0;
    uint16_t section = 0;
    for (const auto& fn : result.functions_) {
        if (section != fn.range.section) { section = fn.range.section; maximum = 0; }
        maximum = (std::max)(maximum,uint64_t(fn.range.start)+fn.range.length);
        result.maximum_ends_.push_back(maximum);
    }
    return result;
}

void PdbLocations::ReadModule(const std::string& bytes) {
    if (Number(bytes,0) != 4) throw std::runtime_error("Unsupported CodeView module format");
    Function* function = nullptr;
    std::vector<Range> scopes;
    std::optional<PdbLocalLocation> local;
    uint32_t frame_flags = 0;
    unsigned ignored_scope = 0;
    for (size_t pos = 4; pos < bytes.size();) {
        const auto length = Number(bytes,pos,2);
        if (length < 2 || length > bytes.size()-pos-2) throw std::runtime_error("Invalid CodeView symbol length");
        const auto kind = Number(bytes,pos+2,2);
        const auto record = Bytes(bytes).substr(pos+4,length-2);
        pos += length+2;
        if (kind == 0x110f || kind == 0x1110 || kind == 0x1146 || kind == 0x1147) {
            if (functions_.size() >= 250000) throw std::runtime_error("PDB function budget exceeded");
            const Range range{static_cast<uint16_t>(Number(record,32,2)),Number(record,28),Number(record,12),{}};
            functions_.push_back({range,{}});
            function = &functions_.back(); scopes = {range}; local.reset(); frame_flags = 0; ignored_scope = 0;
            continue;
        }
        if (!function) continue;
        if (kind == 0x114d || kind == 0x115d || kind == 0x1132) { // inline/separate code scopes
            ++ignored_scope; local.reset(); continue;
        }
        if (kind == 0x0006 || kind == 0x114e || kind == 0x114f) {
            local.reset();
            if (ignored_scope) --ignored_scope;
            else if (scopes.size() > 1 && kind == 0x0006) scopes.pop_back();
            else { function = nullptr; scopes.clear(); }
            continue;
        }
        if (ignored_scope) { if (kind == 0x1103) ++ignored_scope; continue; }
        if (kind == 0x1012) { frame_flags = Number(record,22); continue; }
        if (kind == 0x1103) { // S_BLOCK32
            if (scopes.size() >= 64) throw std::runtime_error("PDB lexical scope depth exceeded");
            scopes.push_back({static_cast<uint16_t>(Number(record,16,2)),Number(record,12),Number(record,8),{}});
            local.reset(); continue;
        }
        const auto append = [&](PdbLocalLocation value, Range range) {
            if (!value.reg || value.name.empty() || scopes.empty()) return;
            const auto& scope = scopes.back();
            if (range.section != scope.section) return;
            // A range must be wholly inside its lexical scope. Never widen a
            // range to guess a location for an optimized-out variable.
            if (range.start < scope.start || uint64_t(range.start)+range.length > uint64_t(scope.start)+scope.length) return;
            if (function->locals.size() >= 16384) throw std::runtime_error("PDB local range budget exceeded");
            value.scope_depth = static_cast<unsigned>(scopes.size());
            function->locals.push_back({std::move(value),std::move(range)});
        };
        if (kind == 0x113e) { // S_LOCAL
            local = PdbLocalLocation{Name(record,6),Number(record,0),0,0,false,(Number(record,4,2)&1)!=0};
            continue;
        }
        if (kind == 0x1111) { // S_REGREL32 (older unoptimized CodeView)
            local.reset();
            append({Name(record,10),Number(record,4),static_cast<uint16_t>(Number(record,8,2)),
                std::bit_cast<int32_t>(Number(record,0)),false,false},scopes.back());
            continue;
        }
        if (!local) continue;
        auto value = *local;
        size_t range_at = 0;
        if (kind == 0x1142 || kind == 0x1144) { // frame-pointer relative
            value.reg = FrameRegister(frame_flags,value.parameter);
            value.offset = std::bit_cast<int32_t>(Number(record,0));
            if (kind == 0x1144) { append(std::move(value),scopes.back()); continue; }
            range_at = 4;
        } else if (kind == 0x1141) { // register
            value.reg = static_cast<uint16_t>(Number(record,0,2)); value.in_register = true; range_at = 4;
        } else if (kind == 0x1145) { // register-relative, reject subfield spills
            if (Number(record,2,2)&1) continue;
            value.reg = static_cast<uint16_t>(Number(record,0,2));
            value.offset = std::bit_cast<int32_t>(Number(record,4)); range_at = 8;
        } else {
            if (kind < 0x113f || kind > 0x1145) local.reset();
            continue;
        }
        Range range{static_cast<uint16_t>(Number(record,range_at+4,2)),Number(record,range_at),Number(record,range_at+6,2),{}};
        for (size_t gap = range_at+8; gap+4 <= record.size(); gap += 4) {
            const auto start = Number(record,gap,2), size = Number(record,gap+2,2);
            if (uint32_t(start)+size > range.length) throw std::runtime_error("Invalid CodeView live-range gap");
            range.gaps.emplace_back(static_cast<uint16_t>(start),static_cast<uint16_t>(size));
        }
        append(std::move(value),std::move(range));
    }
}

std::vector<PdbLocalLocation> PdbLocations::At(uint16_t section, uint32_t pc) const {
    const Function* function = nullptr;
    auto end = std::upper_bound(functions_.begin(),functions_.end(),std::pair{section,pc},
        [](const auto& key,const auto& item) { return key < std::pair{item.range.section,item.range.start}; });
    while (end != functions_.begin()) {
        const auto index = static_cast<size_t>(--end-functions_.begin());
        if (end->range.section != section || maximum_ends_[index] <= pc) break;
        if (!end->range.Contains(section,pc)) continue;
        if (function) return {}; // folded or overlapping functions: ambiguous
        function = &*end;
    }
    if (!function) return {};
    struct Candidate { unsigned depth; std::optional<PdbLocalLocation> location; };
    std::map<std::string, Candidate> active;
    for (const auto& location : function->locals) if (location.range.Contains(section, pc)) {
        const auto& value = location.value;
        const auto [it, inserted] = active.try_emplace(value.name, Candidate{value.scope_depth, value});
        if (inserted) continue;
        auto& previous = it->second;
        if (value.scope_depth > previous.depth) { previous = {value.scope_depth, value}; continue; }
        if (value.scope_depth < previous.depth || !previous.location) continue;
        const auto& old = *previous.location;
        if (old.type != value.type || old.reg != value.reg || old.offset != value.offset || old.in_register != value.in_register)
            previous.location.reset();
    }
    std::vector<PdbLocalLocation> result;
    for (auto& [name, candidate] : active) if (candidate.location) result.push_back(std::move(*candidate.location));
    return result;
}

} // namespace winand::devtools
