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

// PDB's named-stream map follows the 28-byte identity header. Read only
// the /names stream; C13 checksum records refer to offsets in this table.
std::string SourceNames(Msf& msf, Bytes info) {
    const auto length = Number(info,28);
    if (length > info.size()-32) throw std::runtime_error("Invalid PDB named streams");
    const auto keys = info.substr(32,length);
    size_t cursor = 32+length;
    const auto count = Number(info,cursor), capacity = Number(info,cursor+4); cursor += 8;
    if (count > capacity || capacity > 1000000) throw std::runtime_error("Invalid PDB name map");
    const auto skip_bits = [&]() {
        const auto words = Number(info,cursor); cursor += 4;
        if (words > (capacity+31)/32 || words > (info.size()-cursor)/4) throw std::runtime_error("Invalid PDB name bitmap");
        cursor += size_t(words)*4;
    };
    skip_bits(); skip_bits();
    for (uint32_t i = 0; i < count; ++i) {
        const auto key = Number(info,cursor), stream = Number(info,cursor+4); cursor += 8;
        if (Name(keys,key) != "/names") continue;
        const auto data = msf.Get(stream,64*1024*1024);
        if (Number(data,0) != 0xeffeeffe || (Number(data,4) != 1 && Number(data,4) != 2)) throw std::runtime_error("Unsupported PDB source names");
        const auto bytes = Number(data,8);
        if (bytes > data.size()-12) throw std::runtime_error("Truncated PDB source names");
        return data.substr(12,bytes);
    }
    return {};
}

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
    std::string names;
    try { names = SourceNames(msf,info); } catch (const std::exception&) {}
    size_t total = 0, line_bytes = 0;
    for (size_t pos = 0; pos < modules.size();) {
        if (modules.size()-pos < 64) throw std::runtime_error("Truncated DBI module header");
        const auto stream = Number(modules,pos+34,2);
        const auto symbols = Number(modules,pos+36);
        const auto c11 = Number(modules,pos+40), c13 = Number(modules,pos+44);
        const auto end = EndString(modules,EndString(modules,pos+64)+1)+1;
        pos = (end+3)&~size_t(3);
        if (pos > modules.size()) throw std::runtime_error("Invalid DBI module padding");
        if (stream == UINT16_MAX || !symbols) continue;
        if (symbols > 128*1024*1024-total) throw std::runtime_error("PDB local symbol budget exceeded");
        total += symbols;
        const auto old_functions = result.functions_.size();
        try { result.ReadModule(msf.Get(stream,128*1024*1024,symbols)); }
        catch (const std::exception&) { result.functions_.resize(old_functions); }
        if (c13 && c13 <= 128*1024*1024-line_bytes && uint64_t(symbols)+c11+c13 <= 128*1024*1024) {
            line_bytes += c13;
            const auto old_lines = result.lines_.size(), old_sources = result.sources_.size();
            try {
                const auto data = msf.Get(stream,128*1024*1024,size_t(symbols)+c11+c13);
                result.ReadLines(Bytes(data).substr(size_t(symbols)+c11,c13),names);
            } catch (const std::exception&) {
                result.lines_.resize(old_lines); result.sources_.resize(old_sources);
            }
        }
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
    std::sort(result.lines_.begin(),result.lines_.end(),[](const auto& a,const auto& b) {
        return std::pair{a.section,a.start} < std::pair{b.section,b.start};
    });
    maximum = 0; section = 0;
    for (const auto& line : result.lines_) {
        if (section != line.section) { section = line.section; maximum = 0; }
        maximum = (std::max)(maximum,uint64_t(line.start)+line.length);
        result.maximum_line_ends_.push_back(maximum);
    }
    // Type information is optional (e.g. FASTLINK or unsupported streams).
    // A type parse failure must not discard the verified location provider.
    try { result.ReadTypes(msf.Get(2,128*1024*1024)); }
    catch (const std::exception&) { result.types_.clear(); result.definitions_.clear(); result.first_type_ = 0; }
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

void PdbLocations::ReadLines(Bytes bytes, Bytes names) {
    Bytes checksums, local_names;
    std::vector<Bytes> contributions;
    for (size_t cursor = 0; cursor < bytes.size();) {
        const auto kind = Number(bytes,cursor), length = Number(bytes,cursor+4); cursor += 8;
        if (length > bytes.size()-cursor) throw std::runtime_error("Truncated C13 subsection");
        const auto data = bytes.substr(cursor,length);
        if (kind == 0xf2) contributions.push_back(data);
        else if (kind == 0xf3) local_names = data;
        else if (kind == 0xf4) checksums = data;
        cursor += (size_t(length)+3)&~size_t(3);
        if (cursor > bytes.size()) throw std::runtime_error("Truncated C13 padding");
    }
    if (!local_names.empty()) names = local_names;
    if (names.empty() || checksums.empty()) return;
    std::map<uint32_t,uint32_t> files;
    for (size_t cursor = 0; cursor < checksums.size();) {
        const auto offset = Number(checksums,cursor);
        const auto size = Number(checksums,cursor+4,1), kind = Number(checksums,cursor+5,1);
        if (size > checksums.size()-cursor-6 || size > 64 || sources_.size() >= 250000) throw std::runtime_error("Invalid C13 checksum");
        PdbSourceLine source{Name(names,offset),0,static_cast<uint8_t>(kind),{}};
        for (unsigned i = 0; i < size; ++i) source.checksum.push_back(static_cast<uint8_t>(checksums[cursor+6+i]));
        files.emplace(static_cast<uint32_t>(cursor),static_cast<uint32_t>(sources_.size()));
        sources_.push_back(std::move(source));
        cursor += (size_t(6)+size+3)&~size_t(3);
        if (cursor > checksums.size()) throw std::runtime_error("Truncated C13 checksum padding");
    }
    for (const auto contribution : contributions) {
        const auto start = Number(contribution,0), section = Number(contribution,4,2), flags = Number(contribution,6,2), length = Number(contribution,8);
        if (!section || uint64_t(start)+length > UINT32_MAX+uint64_t{1}) continue;
        struct Entry { uint32_t offset, source, line; };
        std::vector<Entry> entries;
        for (size_t cursor = 12; cursor < contribution.size();) {
            const auto file = Number(contribution,cursor), count = Number(contribution,cursor+4), block = Number(contribution,cursor+8);
            if (block < 12 || block > contribution.size()-cursor || count > (block-12)/((flags&1)?12:8) || count > 1000000-entries.size())
                throw std::runtime_error("Invalid C13 line block");
            const auto source = files.find(file);
            if (source == files.end()) throw std::runtime_error("Invalid C13 file index");
            for (size_t i = 0; i < count; ++i) {
                const auto offset = Number(contribution,cursor+12+i*8), line = Number(contribution,cursor+16+i*8)&0xffffff;
                if (offset < length) entries.push_back({offset,source->second,line});
            }
            cursor += block;
        }
        std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){ return a.offset < b.offset; });
        for (size_t i = 0; i < entries.size();) {
            size_t next = i+1;
            while (next < entries.size() && entries[next].offset == entries[i].offset) ++next;
            const auto end = next < entries.size() ? entries[next].offset : length;
            const auto& entry = entries[i];
            const bool same = std::all_of(entries.begin()+i,entries.begin()+next,[&](const auto& candidate) { return candidate.source==entry.source && candidate.line==entry.line; });
            // Hidden/step-control entries still end the previous range but are not source lines.
            if (same && entry.line && entry.line != 0xfeefee && entry.line != 0xf00f00 && end > entry.offset) {
                if (lines_.size() >= 2000000) throw std::runtime_error("C13 line budget exceeded");
                lines_.push_back({static_cast<uint16_t>(section),start+entry.offset,end-entry.offset,entry.source,entry.line});
            }
            i = next;
        }
    }
}

std::optional<PdbSourceLine> PdbLocations::LineAt(uint16_t section,uint32_t pc) const {
    std::optional<PdbSourceLine> result;
    auto end = std::upper_bound(lines_.begin(),lines_.end(),std::pair{section,pc},[](const auto& key,const auto& line) { return key < std::pair{line.section,line.start}; });
    while (end != lines_.begin()) {
        const auto index = static_cast<size_t>(--end-lines_.begin());
        if (end->section != section || maximum_line_ends_[index] <= pc) break;
        if (pc < end->start || pc-end->start >= end->length) continue;
        auto source = sources_[end->source]; source.line = end->line;
        if (result && (result->file != source.file || result->line != source.line || result->checksum_kind != source.checksum_kind || result->checksum != source.checksum)) return {};
        result = std::move(source);
    }
    return result;
}

std::vector<PdbLocations::LineAddress> PdbLocations::Addresses(std::string_view filename, uint32_t line) const {
    const auto basename = [](std::string_view path) { const auto slash = path.find_last_of("/\\"); return slash == path.npos ? path : path.substr(slash+1); };
    const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c+('a'-'A') : c; };
    std::vector<LineAddress> result;
    for (const auto& entry : lines_) {
        if (entry.line != line) continue;
        auto source = sources_[entry.source];
        const auto name = basename(source.file);
        if (name.size() != filename.size() || !std::equal(name.begin(),name.end(),filename.begin(),[&](auto a,auto b){return fold(a)==fold(b);})) continue;
        if (result.size() >= 4096) return {};
        source.line = line;
        result.push_back({entry.section,entry.start,std::move(source)});
    }
    return result;
}

namespace {
// CodeView numeric leaves use an inline unsigned value below LF_NUMERIC.
// Type sizes and member offsets must be nonnegative and fit uint64_t.
uint64_t Numeric(Bytes record, size_t& cursor) {
    const auto leaf = Number(record,cursor,2); cursor += 2;
    if (leaf < 0x8000) return leaf;
    unsigned width = 0; bool signed_value = false;
    switch (leaf) {
    case 0x8000: width = 1; signed_value = true; break;
    case 0x8001: width = 2; signed_value = true; break;
    case 0x8002: width = 2; break;
    case 0x8003: width = 4; signed_value = true; break;
    case 0x8004: width = 4; break;
    case 0x8009: width = 8; signed_value = true; break;
    case 0x800a: width = 8; break;
    default: throw std::runtime_error("Unsupported CodeView numeric leaf");
    }
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) value |= uint64_t(Number(record,cursor+i,1)) << (8*i);
    cursor += width;
    if (signed_value && (value & (uint64_t{1} << (width*8-1)))) throw std::runtime_error("Negative CodeView size or offset");
    return value;
}
struct AggregateHeader { uint32_t fields; uint16_t properties; uint64_t size; std::string name, key; };
AggregateHeader Aggregate(Bytes record, unsigned leaf) {
    const auto properties = static_cast<uint16_t>(Number(record,2,2));
    const auto fields = Number(record,4);
    size_t cursor = leaf == 0x1506 ? 8 : 16;
    const auto size = Numeric(record,cursor);
    const auto name = Name(record,cursor);
    cursor = EndString(record,cursor)+1;
    const auto key = properties & 0x200 ? Name(record,cursor) : name;
    return {fields,properties,size,name,key};
}
}

void PdbLocations::ReadTypes(const std::string& bytes) {
    if (Number(bytes,0) != 20040203) throw std::runtime_error("Unsupported TPI version");
    const auto header = Number(bytes,4), first = Number(bytes,8), end = Number(bytes,12), length = Number(bytes,16);
    if (header < 56 || header > bytes.size() || length > bytes.size()-header || first < 0x1000 || end < first || end-first > 2000000)
        throw std::runtime_error("Invalid TPI header");
    first_type_ = first;
    types_.reserve(end-first);
    const auto records = Bytes(bytes).substr(header,length);
    for (size_t cursor = 0; cursor < records.size();) {
        const auto size = Number(records,cursor,2);
        if (size < 2 || size > records.size()-cursor-2 || types_.size() >= end-first) throw std::runtime_error("Invalid TPI record");
        types_.emplace_back(records.substr(cursor+2,size)); cursor += size+2;
    }
    if (types_.size() != end-first) throw std::runtime_error("Truncated TPI records");
    for (size_t i = 0; i < types_.size(); ++i) {
        const auto leaf = Number(types_[i],0,2);
        if (leaf != 0x1504 && leaf != 0x1505 && leaf != 0x1506) continue;
        try {
            const auto aggregate = Aggregate(Bytes(types_[i]).substr(2),leaf);
            if (!(aggregate.properties & 0x80) && !aggregate.key.empty()) {
                const auto [entry,inserted] = definitions_.try_emplace(aggregate.key,first_type_+static_cast<uint32_t>(i));
                if (!inserted) entry->second = 0; // do not resolve ambiguous forward references
            }
        } catch (const std::exception&) {}
    }
}

std::optional<PdbType> PdbLocations::Type(uint32_t index) const {
    try { return Type(index,0); } catch (const std::exception&) { return {}; }
}

std::optional<PdbType> PdbLocations::Type(uint32_t index, unsigned depth) const {
    if (depth >= 32 || !index) return {};
    if (index < 0x1000) {
        // AMD64 near64 pointer to a simple type. Other pointer modes are not x64 addresses.
        if ((index & 0xf00) == 0x600) return PdbType{PdbTypeKind::Pointer,8,index&0xff,{}, {}};
        if (index & 0xf00) return {};
        unsigned size = 0;
        switch (index) {
        case 0x10: case 0x20: case 0x30: case 0x68: case 0x69: case 0x70: case 0x7c: size=1; break;
        case 0x11: case 0x21: case 0x31: case 0x71: case 0x72: case 0x73: case 0x7a: size=2; break;
        case 0x12: case 0x22: case 0x32: case 0x40: case 0x74: case 0x75: case 0x7b: size=4; break;
        case 0x13: case 0x23: case 0x33: case 0x41: case 0x76: case 0x77: size=8; break;
        default: return {};
        }
        return PdbType{PdbTypeKind::Scalar,size,index,{}, {}};
    }
    if (index < first_type_ || index-first_type_ >= types_.size()) return {};
    const Bytes bytes = types_[index-first_type_];
    const auto leaf = Number(bytes,0,2);
    const auto record = bytes.substr(2);
    if (leaf == 0x1001) return Type(Number(record,0),depth+1); // LF_MODIFIER
    if (leaf == 0x1002) { // LF_POINTER: no member pointers or far pointers
        const auto attr = Number(record,4), mode = (attr>>5)&7, size = (attr>>13)&63;
        if (size != 8 || (mode != 0 && mode != 1 && mode != 4) || (attr&31) != 12) return {};
        return PdbType{PdbTypeKind::Pointer,size,Number(record,0),{}, {}};
    }
    if (leaf == 0x1503) { // LF_ARRAY
        size_t cursor = 8;
        const auto size = Numeric(record,cursor);
        return PdbType{PdbTypeKind::Array,size,Number(record,0),Name(record,cursor), {}};
    }
    if (leaf == 0x1504 || leaf == 0x1505 || leaf == 0x1506) {
        const auto aggregate = Aggregate(record,leaf);
        if (aggregate.properties & 0x80) {
            const auto full = definitions_.find(aggregate.key);
            if (full == definitions_.end() || !full->second || full->second == index) return {};
            return Type(full->second,depth+1);
        }
        PdbType result{PdbTypeKind::Aggregate,aggregate.size,0,aggregate.name,{}};
        if (aggregate.fields && !ReadFields(aggregate.fields,result.fields,0)) result.fields.clear();
        return result;
    }
    return {};
}

bool PdbLocations::ReadFields(uint32_t index, std::vector<PdbField>& fields, unsigned depth) const {
    if (depth >= 32 || index < first_type_ || index-first_type_ >= types_.size()) return false;
    const Bytes bytes = types_[index-first_type_];
    if (Number(bytes,0,2) != 0x1203) return false; // LF_FIELDLIST
    for (size_t cursor = 2; cursor < bytes.size();) {
        const auto first = Number(bytes,cursor,1);
        if (first >= 0xf1) {
            const auto padding = first&15;
            if (padding > bytes.size()-cursor) return false;
            cursor += padding; continue;
        }
        const auto kind = Number(bytes,cursor,2); cursor += 2;
        if (kind == 0x150d || kind == 0x1400) { // LF_MEMBER, LF_BCLASS
            const auto type = Number(bytes,cursor+2); cursor += 6;
            const auto offset = Numeric(bytes,cursor);
            std::string name = "<base>";
            if (kind == 0x150d) { name = Name(bytes,cursor); cursor = EndString(bytes,cursor)+1; }
            if (fields.size() >= 4096) return false;
            fields.push_back({std::move(name),type,offset});
        } else if (kind == 0x1404) { // LF_INDEX continuation
            const auto next = Number(bytes,cursor+2); cursor += 6;
            if (!ReadFields(next,fields,depth+1)) return false;
        } else if (kind == 0x150e || kind == 0x150f || kind == 0x1510) { // static member, method group, nested type
            cursor += 6; cursor = EndString(bytes,cursor)+1;
        } else if (kind == 0x1511) { // LF_ONEMETHOD
            const auto attr = Number(bytes,cursor,2); cursor += 6;
            const auto property = (attr>>2)&7;
            if (property == 4 || property == 6) cursor += 4;
            cursor = EndString(bytes,cursor)+1;
        } else if (kind == 0x1401 || kind == 0x1402) { // virtual base: skip (requires vbase evaluation)
            cursor += 10; (void)Numeric(bytes,cursor); (void)Numeric(bytes,cursor);
        } else if (kind == 0x1409) { // LF_VFUNCTAB (padding + type)
            cursor += 6;
        } else return false; // no guessing record lengths
        if (cursor > bytes.size()) return false;
    }
    return true;
}

} // namespace winand::devtools
