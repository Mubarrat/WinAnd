#include "live_capture.h"
#include "debug_values.h"
#include "local_selection.h"
#include "encoding.h"
#include <dbghelp.h>
#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cwchar>
#include <cstring>

namespace winand::devtools {
namespace {
struct HandleCloser { void operator()(HANDLE handle) const noexcept { ::CloseHandle(handle); } };
using Handle = std::unique_ptr<void, HandleCloser>;
}
namespace {
struct LocalSymbol { std::wstring name; DWORD64 module, offset, value; ULONG type, size, flags, reg, index; };
struct LocalReadContext { std::vector<LocalSymbol> symbols; bool failed = false; };
std::optional<DWORD64> ReadCvRegister(const CONTEXT& c, ULONG reg) {
    switch (reg) {
    case 328: return c.Rax; case 329: return c.Rbx; case 330: return c.Rcx; case 331: return c.Rdx;
    case 332: return c.Rsi; case 333: return c.Rdi; case 334: return c.Rbp; case 335: return c.Rsp;
    case 336: return c.R8; case 337: return c.R9; case 338: return c.R10; case 339: return c.R11;
    case 340: return c.R12; case 341: return c.R13; case 342: return c.R14; case 343: return c.R15;
    case 33: return c.Rip;
    case 1: return c.Rax & 0xff; case 2: return c.Rcx & 0xff; case 3: return c.Rdx & 0xff; case 4: return c.Rbx & 0xff;
    case 5: return (c.Rax >> 8) & 0xff; case 6: return (c.Rcx >> 8) & 0xff; case 7: return (c.Rdx >> 8) & 0xff; case 8: return (c.Rbx >> 8) & 0xff;
    case 9: return c.Rax & 0xffff; case 10: return c.Rcx & 0xffff; case 11: return c.Rdx & 0xffff; case 12: return c.Rbx & 0xffff;
    case 13: return c.Rsp & 0xffff; case 14: return c.Rbp & 0xffff; case 15: return c.Rsi & 0xffff; case 16: return c.Rdi & 0xffff; case 17: return DWORD(c.Rax); case 18: return DWORD(c.Rcx); case 19: return DWORD(c.Rdx);
    case 20: return DWORD(c.Rbx); case 21: return DWORD(c.Rsp); case 22: return DWORD(c.Rbp); case 23: return DWORD(c.Rsi); case 24: return DWORD(c.Rdi);
    case 324: return c.Rsi & 0xff; case 325: return c.Rdi & 0xff;
    case 326: return c.Rbp & 0xff; case 327: return c.Rsp & 0xff;
    default:
        if (reg >= 344 && reg <= 367) {
            const auto full = ReadCvRegister(c, 336 + (reg-344)%8);
            if (full) return *full & (reg < 352 ? 0xffULL : reg < 360 ? 0xffffULL : 0xffffffffULL);
        }
        if (reg >= 154 && reg <= 161) return c.FltSave.XmmRegisters[reg - 154].Low;
        if (reg >= 252 && reg <= 259) return c.FltSave.XmmRegisters[reg - 252 + 8].Low;
        return {};
    }
}
// DbgHelp exposes CodeView tags as numeric values through TI_GET_SYMTAG.
constexpr DWORD data_tag = 7, udt_tag = 11, enum_tag = 12, pointer_tag = 14,
    array_tag = 15, base_type_tag = 16, typedef_tag = 17, base_class_tag = 18;

template<class T> T TypeInfo(HANDLE process, DWORD64 module, ULONG type, IMAGEHLP_SYMBOL_TYPE_INFO key) {
    T value{};
    ::SymGetTypeInfo(process, module, type, key, &value);
    return value;
}
ULONG CanonicalType(HANDLE process, DWORD64 module, ULONG type) {
    for (unsigned depth = 0; type && depth < 16; ++depth) {
        if (TypeInfo<DWORD>(process, module, type, TI_GET_SYMTAG) != typedef_tag) return type;
        const auto next = TypeInfo<ULONG>(process, module, type, TI_GET_TYPEID);
        if (next == type) return 0;
        type = next;
    }
    return 0;
}
std::wstring TypeName(HANDLE process, DWORD64 module, ULONG type) {
    WCHAR* name = nullptr;
    if (!::SymGetTypeInfo(process, module, type, TI_GET_SYMNAME, &name) || !name) return {};
    std::wstring result(name); ::LocalFree(name); return result;
}
std::wstring ScalarValue(HANDLE process, DWORD64 module, ULONG type, DWORD64 length, DWORD64 value) {
    if (!length || length > 8) return L"<unavailable>";
    if (length < 8) value &= (1ULL << (length * 8)) - 1;
    const auto tag = TypeInfo<DWORD>(process, module, type, TI_GET_SYMTAG);
    const auto basic = TypeInfo<DWORD>(process, module, type, TI_GET_BASETYPE);
    if ((tag == base_type_tag || tag == enum_tag) && (basic == 6 || basic == 13)) {
        if (length < 8 && (value & (1ULL << (length * 8 - 1)))) value |= ~((1ULL << (length * 8)) - 1);
        return std::to_wstring(static_cast<long long>(value));
    }
    if (tag == base_type_tag && (basic == 7 || basic == 14 || basic == 2 || basic == 3)) return std::to_wstring(value);
    if (tag == base_type_tag && basic == 10) return value ? L"true" : L"false";
    if (tag == base_type_tag && basic == 8 && length == 4) { float f; auto bits = static_cast<DWORD>(value); std::memcpy(&f, &bits, 4); return std::to_wstring(f); }
    if (tag == base_type_tag && basic == 8 && length == 8) { double f; std::memcpy(&f, &value, 8); return std::to_wstring(f); }
    wchar_t hex[20]{}; swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(value)); return hex;
}
bool ReadScalar(HANDLE process, DWORD64 address, DWORD64 length, DWORD64& value) {
    SIZE_T got = 0;
    return address && length && length <= 8 && ::ReadProcessMemory(process, reinterpret_cast<void*>(address), &value, static_cast<SIZE_T>(length), &got) && got == length;
}
NativeLocal Describe(HANDLE process, std::wstring name, DWORD64 module, ULONG type, DWORD64 address,
                     std::optional<DWORD64> immediate = {}, DWORD64 size = 0) {
    NativeLocal local{std::move(name), L"<unavailable>", address, module, CanonicalType(process,module,type), false};
    type = local.type;
    if (!type) { local.unavailable_reason = L"No PDB type information"; return local; }
    local.type_name = TypeName(process,module,type);
    const auto tag = TypeInfo<DWORD>(process,module,type,TI_GET_SYMTAG);
    if (!tag) { local.unavailable_reason = L"PDB type record unavailable"; return local; }
    const auto type_length = TypeInfo<DWORD64>(process,module,type,TI_GET_LENGTH);
    const auto length = type_length ? type_length : size;
    local.byte_size = length;
    if (tag == udt_tag || tag == array_tag) {
        if (address && length) {
            local.value = local.type_name.empty() ? (tag == array_tag ? L"<array>" : L"<object>") : local.type_name;
            local.expandable = true;
        }
        if (!local.expandable) local.unavailable_reason = L"Aggregate has no readable storage";
        return local;
    }
    DWORD64 value = 0;
    if (immediate) value = *immediate;
    else if (!ReadScalar(process,address,length,value)) {
        local.unavailable_reason = !address ? L"No live storage for this variable" : !length ? L"Unknown type size" : length > 8 ? L"Unsupported scalar size" : L"Cannot read variable memory";
        return local;
    }
    local.value = ScalarValue(process,module,type,length,value);
    if (tag == pointer_tag && value && length == 8) { local.expandable = true; local.pointee = value; }
    return local;
}
BOOL CALLBACK EnumNativeLocal(PSYMBOL_INFOW sym, ULONG, PVOID context) {
    auto& c = *static_cast<LocalReadContext*>(context);
    if (!(sym->Flags & (SYMFLAG_LOCAL | SYMFLAG_PARAMETER)) || c.symbols.size() >= 1024) return TRUE;
    // Never re-enter DbgHelp from its enumeration callback, or allow a C++
    // exception to escape into the DLL. Copy the transient SYMBOL_INFO first.
    try {
        c.symbols.push_back({std::wstring(sym->Name,sym->NameLen),sym->ModBase,sym->Address,sym->Value,
            sym->TypeIndex,sym->Size,sym->Flags,sym->Register,sym->Index});
    } catch (...) { c.failed = true; return FALSE; }
    return TRUE;
}

std::optional<DWORD64> RelativeAddress(DWORD64 base, DWORD64 offset) {
    if (!base) return {};
    // CodeView relative offsets are signed 32-bit displacements. Some
    // DbgHelp versions zero-extend them, others sign-extend to ULONG64.
    const auto signed_offset = static_cast<int32_t>(static_cast<uint32_t>(offset));
    if (signed_offset < 0) {
        const auto magnitude = static_cast<DWORD64>(-static_cast<int64_t>(signed_offset));
        if (base < magnitude) return {};
        return base - magnitude;
    }
    if (base > UINT64_MAX - static_cast<DWORD64>(signed_offset)) return {};
    return base + static_cast<DWORD64>(signed_offset);
}
struct SimpleType { ScalarKind kind; unsigned size; const wchar_t* name; };
std::optional<SimpleType> CvSimpleType(uint32_t type) {
    switch (type) {
    case 0x10: case 0x68: case 0x70: return SimpleType{ScalarKind::Signed,1,L"char"};
    case 0x20: case 0x69: case 0x7c: return SimpleType{ScalarKind::Unsigned,1,L"unsigned char"};
    case 0x11: case 0x72: return SimpleType{ScalarKind::Signed,2,L"short"};
    case 0x21: case 0x71: case 0x73: case 0x7a: return SimpleType{ScalarKind::Unsigned,2,L"unsigned short"};
    case 0x12: case 0x74: return SimpleType{ScalarKind::Signed,4,L"int"};
    case 0x22: case 0x75: case 0x7b: return SimpleType{ScalarKind::Unsigned,4,L"unsigned int"};
    case 0x13: case 0x76: return SimpleType{ScalarKind::Signed,8,L"long long"};
    case 0x23: case 0x77: return SimpleType{ScalarKind::Unsigned,8,L"unsigned long long"};
    case 0x30: return SimpleType{ScalarKind::Boolean,1,L"bool"};
    case 0x31: return SimpleType{ScalarKind::Boolean,2,L"bool"};
    case 0x32: return SimpleType{ScalarKind::Boolean,4,L"bool"};
    case 0x33: return SimpleType{ScalarKind::Boolean,8,L"bool"};
    case 0x40: return SimpleType{ScalarKind::Float,4,L"float"};
    case 0x41: return SimpleType{ScalarKind::Float,8,L"double"};
    default: return {};
    }
}
NativeLocal DescribeSimple(HANDLE process, std::wstring name, DWORD64 module, ULONG dbgtype,
        uint32_t cvtype, DWORD64 address, std::optional<DWORD64> immediate) {
    auto local = Describe(process,name,module,dbgtype,address,immediate);
    const auto type = CvSimpleType(cvtype);
    if (!type) return local;
    local.codeview_type = cvtype;
    local.byte_size = type->size;
    local.expandable = false; local.pointee = 0;
    if (local.type_name.empty()) local.type_name = type->name;
    DWORD64 bits = 0;
    if (immediate) bits = *immediate;
    else if (!ReadScalar(process,address,type->size,bits)) {
        local.value = L"<unavailable>"; local.unavailable_reason = L"Cannot read CodeView live location"; return local;
    }
    if (type->size < 8) bits &= (1ULL << (type->size*8))-1;
    switch (type->kind) {
    case ScalarKind::Signed:
        if (type->size < 8 && (bits & (1ULL << (type->size*8-1)))) bits |= ~((1ULL << (type->size*8))-1);
        local.value = std::to_wstring(static_cast<int64_t>(bits)); break;
    case ScalarKind::Unsigned: local.value = std::to_wstring(bits); break;
    case ScalarKind::Boolean: local.value = bits ? L"true" : L"false"; break;
    case ScalarKind::Float:
        if (type->size == 4) { float value; const auto word = static_cast<uint32_t>(bits); std::memcpy(&value,&word,4); local.value = std::to_wstring(value); }
        else { double value; std::memcpy(&value,&bits,8); local.value = std::to_wstring(value); }
        break;
    }
    local.expandable = false; local.unavailable_reason.clear();
    return local;
}
// A raw CodeView type index is never passed to DbgHelp. Both providers use
// distinct ID spaces. Use the PDB type graph for live locations when possible.
NativeLocal DescribePdb(HANDLE process, const PdbLocations& pdb, std::wstring name,
        DWORD64 module, uint32_t cvtype, DWORD64 address, std::optional<DWORD64> immediate = {}) {
    NativeLocal local{std::move(name),L"<unavailable>",address,module,0,false};
    const auto type = pdb.Type(cvtype);
    if (!type || !type->size) { local.unavailable_reason = L"Unsupported CodeView type"; return local; }
    local.codeview_type = cvtype;
    local.byte_size = type->size;
    if (type->kind == PdbTypeKind::Scalar) {
        auto result = DescribeSimple(process,local.name,module,0,type->element,address,immediate);
        result.codeview_type = cvtype;
        return result;
    }
    if (type->kind == PdbTypeKind::Pointer) {
        DWORD64 value = 0;
        if (immediate) value = *immediate;
        else if (!ReadScalar(process,address,type->size,value)) {
            local.unavailable_reason = L"Cannot read pointer storage"; return local;
        }
        local.value = HexAddress(value);
        local.type_name = L"pointer";
        if (const auto target = pdb.Type(type->element)) {
            if (!target->name.empty()) local.type_name = winand::decode_text(target->name) + L"*";
            else if (const auto scalar = CvSimpleType(target->element); target->kind == PdbTypeKind::Scalar && scalar)
                local.type_name = std::wstring(scalar->name) + L"*";
            local.expandable = value && target->size;
        }
        local.pointee = value;
        return local;
    }
    local.type_name = type->name.empty() ? (type->kind == PdbTypeKind::Array ? L"array" : L"aggregate") : winand::decode_text(type->name);
    // Do not claim register-resident aggregates are readable from memory.
    MEMORY_BASIC_INFORMATION region{};
    if (!address || !::VirtualQueryEx(process,reinterpret_cast<void*>(address),&region,sizeof(region)) ||
        region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        local.unavailable_reason = L"Aggregate has no readable storage"; return local;
    }
    local.value = local.type_name;
    local.expandable = type->kind == PdbTypeKind::Array ? pdb.Type(type->element).has_value() : !type->fields.empty();
    return local;
}
} // namespace

const PdbLocations* LiveCapture::NativePdb(DWORD64 module) const {
    if (!module) return nullptr;
    auto entry = pdb_locations_.find(module);
    if (entry == pdb_locations_.end()) {
        IMAGEHLP_MODULEW64 info{}; info.SizeOfStruct = sizeof(info);
        if (!::SymGetModuleInfoW64(process_,module,&info) || info.SymType == SymDeferred) return nullptr;
        entry = pdb_locations_.try_emplace(module).first;
        if (!info.PdbUnmatched && !info.DbgUnmatched && info.LoadedPdbName[0] && info.PdbAge) {
            std::array<uint8_t,16> guid{};
            static_assert(sizeof(info.PdbSig70) == 16);
            std::memcpy(guid.data(),&info.PdbSig70,guid.size());
            try { entry->second = PdbLocations::Read(info.LoadedPdbName,guid,info.PdbAge); }
            catch (const std::exception&) {} // DbgHelp remains the fallback for unsupported PDBs.
        }
    }
    return entry->second ? &*entry->second : nullptr;
}

const std::vector<std::pair<uint32_t,uint32_t>>& LiveCapture::NativePeSections(DWORD64 module) const {
    static const std::vector<std::pair<uint32_t,uint32_t>> empty;
    if (!module) return empty;
    if (const auto found = pdb_sections_.find(module); found != pdb_sections_.end()) return found->second;
    const auto read = [&](DWORD64 address, void* dest, SIZE_T length) {
        SIZE_T got = 0;
        return address <= UINT64_MAX-length && ::ReadProcessMemory(process_,reinterpret_cast<void*>(address),dest,length,&got) && got == length;
    };
    IMAGE_DOS_HEADER dos{};
    if (!read(module,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 1024*1024) return empty;
    IMAGE_NT_HEADERS64 nt{};
    const auto nt_address = module+static_cast<DWORD64>(dos.e_lfanew);
    if (!read(nt_address,&nt,sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64) ||
        !nt.FileHeader.NumberOfSections || nt.FileHeader.NumberOfSections > 96) return empty;
    const auto table = nt_address+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+nt.FileHeader.SizeOfOptionalHeader;
    std::vector<std::pair<uint32_t,uint32_t>> sections;
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER section{};
        if (!read(table+i*sizeof(section),&section,sizeof(section))) return empty;
        const auto size = (std::max)(section.Misc.VirtualSize,section.SizeOfRawData);
        sections.emplace_back(section.VirtualAddress,size);
    }
    return pdb_sections_.emplace(module,std::move(sections)).first->second;
}

std::optional<std::pair<uint16_t,uint32_t>> LiveCapture::NativePdbSection(DWORD64 module, DWORD64 pc) const {
    if (!module || pc < module || pc-module > UINT32_MAX) return {};
    const auto rva = pc-module;
    const auto& sections = NativePeSections(module);
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto [start,size] = sections[i];
        if (rva >= start && rva-start < size) return std::pair{static_cast<uint16_t>(i+1),static_cast<uint32_t>(rva-start)};
    }
    return {};
}

std::vector<PdbLocalLocation> LiveCapture::NativePdbLocations(DWORD64 pc) const {
    const auto module = ::SymGetModuleBase64(process_,pc);
    const auto* pdb = NativePdb(module);
    const auto section = pdb ? NativePdbSection(module,pc) : std::nullopt;
    return section ? pdb->At(section->first,section->second) : std::vector<PdbLocalLocation>{};
}

std::optional<PdbSourceLine> LiveCapture::NativePdbLine(DWORD64 pc) const {
    const auto module = ::SymGetModuleBase64(process_,pc);
    const auto* pdb = NativePdb(module);
    const auto section = pdb ? NativePdbSection(module,pc) : std::nullopt;
    return section ? pdb->LineAt(section->first,section->second) : std::nullopt;
}

std::vector<NativeLocal> LiveCapture::NativeLocals(DWORD id, unsigned depth) const {
    if (!symbols_ || depth >= 64) return {};
    const auto frames = NativeFrames(id);
    if (depth >= frames.size()) return {};
    const auto& frame = frames[depth];
    IMAGEHLP_STACK_FRAME scope{};
    scope.InstructionOffset = frame.pc - (depth && frame.pc ? 1 : 0);
    scope.FrameOffset = frame.frame; scope.StackOffset = frame.stack;
    ::SetLastError(ERROR_SUCCESS);
    if (!::SymSetContext(process_, &scope, nullptr) && ::GetLastError() != ERROR_SUCCESS)
        throw std::runtime_error("Could not select PDB scope for the requested stack frame.");
    LocalReadContext state;
    ::SetLastError(ERROR_SUCCESS);
    const auto enumerated = ::SymEnumSymbolsW(process_, 0, nullptr, EnumNativeLocal, &state);
    const auto enumeration_error = ::GetLastError();
    const auto pc = scope.InstructionOffset;
    const auto module = ::SymGetModuleBase64(process_,pc);
    const auto raw = NativePdbLocations(pc);
    if (state.failed || (!enumerated && enumeration_error != ERROR_SUCCESS && raw.empty()))
        throw std::runtime_error("Could not enumerate PDB locals for this frame.");
    std::map<std::wstring,PdbLocalLocation> locations;
    for (const auto& location : raw) {
        try { locations.emplace(winand::decode_text(location.name),location); } catch (const std::exception&) {}
    }
    std::vector<NativeLocal> result;
    const auto reg = [&](ULONG number) -> std::optional<DWORD64> {
        if (number == 335) return frame.stack;
        // VFRAME is the canonical caller stack address, not the arbitrary RBP register.
        if (number == 30006) return depth+1 < frames.size() ? std::optional<DWORD64>{frames[depth+1].stack} : std::nullopt;
        if (depth && number != 329 && number != 332 && number != 333 && number != 334 &&
            !(number >= 340 && number <= 343)) return {};
        if (frame.registers_valid) return ReadCvRegister(frame.registers,number);
        return {};
    };
    const auto raw_local = [&](const std::wstring& name, const PdbLocalLocation& loc, ULONG type) {
        const auto base = reg(loc.reg);
        const auto address = base && !loc.in_register ? RelativeAddress(*base,static_cast<uint32_t>(loc.offset)).value_or(0) : 0;
        const auto immediate = loc.in_register ? base : std::nullopt;
        auto value = DescribeSimple(process_,name,module,type,loc.type,address,immediate);
        if (const auto* pdb = NativePdb(module)) {
            auto direct = DescribePdb(process_,*pdb,name,module,loc.type,address,immediate);
            // Preserve DbgHelp's richer metadata where the raw type graph is
            // incomplete; otherwise prefer the verified CodeView type/location.
            if (direct.unavailable_reason.empty() &&
                (direct.expandable || !value.expandable || !value.unavailable_reason.empty()))
                value = std::move(direct);
        }
        value.thread = id ? id : StoppedThread();
        if (!address && !immediate) {
            value.value = L"<unavailable>";
            value.unavailable_reason = L"CodeView register is not recoverable for this frame";
        }
        return value;
    };
    std::map<std::wstring, unsigned> raw_counts;
    for (const auto& location : raw) {
        try { ++raw_counts[winand::decode_text(location.name)]; } catch (const std::exception&) {}
    }
    std::set<std::wstring> emitted_raw;
    for (const auto& sym : state.symbols) {
        const auto owner = sym.module ? sym.module : module;
        auto type = sym.type;
        if ((!type || !TypeInfo<DWORD>(process_,owner,type,TI_GET_SYMTAG)) && sym.index)
            type = TypeInfo<ULONG>(process_,owner,sym.index,TI_GET_TYPEID);
        if (const auto found = locations.find(sym.name); found != locations.end() && raw_counts[sym.name] == 1 && owner == module) {
            // All provider records for this unique live location use the same
            // CodeView address; selection below retains the best type metadata.
            result.push_back(raw_local(sym.name, found->second, type));
            emitted_raw.insert(sym.name);
            continue;
        }
        DWORD64 address = 0;
        std::optional<DWORD64> immediate;
        if (sym.flags & (SYMFLAG_VALUEPRESENT | SYMFLAG_CONSTANT)) immediate = sym.value;
        else if (sym.flags & SYMFLAG_REGREL) { if (auto base = reg(sym.reg)) address = RelativeAddress(*base,sym.offset).value_or(0); }
        else if (sym.flags & SYMFLAG_REGISTER) immediate = reg(sym.reg);
        else if (sym.flags & SYMFLAG_FRAMEREL) {
            const auto base = sym.reg ? reg(sym.reg) : (frame.frame ? std::optional<DWORD64>{frame.frame} : std::nullopt);
            if (base) address = RelativeAddress(*base,sym.offset).value_or(0);
        } else if (!(sym.flags & (SYMFLAG_TLSREL | SYMFLAG_ILREL | SYMFLAG_LOCAL | SYMFLAG_PARAMETER))) address = sym.offset;
        auto local = Describe(process_,sym.name,owner,type,address,immediate,sym.size);
        local.thread = id ? id : StoppedThread();
        if (!local.unavailable_reason.empty())
            local.unavailable_reason += L" [flags=" + HexAddress(sym.flags) + L", reg=" + std::to_wstring(sym.reg) +
                L", offset=" + HexAddress(sym.offset) + L", type=" + std::to_wstring(type) + L"]";
        result.push_back(std::move(local));
    }
    for (const auto& [name,location] : locations)
        if (!emitted_raw.count(name) && raw_counts[name] == 1) result.push_back(raw_local(name,location,0));
    return SelectLocals(std::move(result));
}


std::vector<NativeLocal> LiveCapture::NativeChildren(const NativeLocal& variable, size_t start, size_t count) const {
    if (!StoppedThread() || !symbols_ || !variable.expandable || (!variable.type && !variable.codeview_type) || count > 1000 || start > 0x7fffffff)
        throw std::runtime_error("Invalid native variable expansion.");
    std::vector<NativeLocal> result;
    if (!count) return result;
    const auto add = [&](NativeLocal local) { local.thread = variable.thread; result.push_back(std::move(local)); };
    const auto module = variable.module;
    if (!variable.type && variable.codeview_type) {
        const auto* pdb = NativePdb(module);
        const auto type = pdb ? pdb->Type(variable.codeview_type) : std::nullopt;
        if (!type) return result;
        const auto child = [&](std::wstring name, uint32_t cvtype, DWORD64 address) {
            add(DescribePdb(process_,*pdb,std::move(name),module,cvtype,address));
        };
        if (type->kind == PdbTypeKind::Pointer) {
            if (!start && variable.pointee) child(L"*",type->element,variable.pointee);
        } else if (type->kind == PdbTypeKind::Array) {
            const auto element = pdb->Type(type->element);
            if (!element || !element->size || !variable.address || type->size % element->size) return result;
            for (uint64_t i = start; i < type->size/element->size && result.size() < count; ++i) {
                if (i > (UINT64_MAX-variable.address)/element->size) break;
                child(L"[" + std::to_wstring(i) + L"]",type->element,variable.address+i*element->size);
            }
        } else if (type->kind == PdbTypeKind::Aggregate && variable.address) {
            size_t i = 0;
            for (const auto& field : type->fields) {
                const auto member = pdb->Type(field.type);
                if (!member || field.offset > type->size || member->size > type->size-field.offset || field.offset > UINT64_MAX-variable.address) continue;
                if (i++ < start) continue;
                child(winand::decode_text(field.name),field.type,variable.address+field.offset);
                if (result.size() >= count) break;
            }
        }
        return result;
    }
    const auto type = variable.type;
    const auto tag = TypeInfo<DWORD>(process_,module,type,TI_GET_SYMTAG);
    const auto element = TypeInfo<ULONG>(process_,module,type,TI_GET_TYPEID);
    const auto size = TypeInfo<DWORD64>(process_,module,element,TI_GET_LENGTH);
    if (tag == pointer_tag) {
        if (!start && variable.pointee && element && size)
            add(Describe(process_,L"*",module,element,variable.pointee));
        return result;
    }
    if (tag == array_tag) {
        const auto total = TypeInfo<DWORD64>(process_,module,type,TI_GET_LENGTH);
        if (!size || !variable.address || !total || total % size) return result;
        const auto length = total / size;
        for (auto i = static_cast<DWORD64>(start); i < length && result.size() < count; ++i) {
            if (i > (UINT64_MAX - variable.address) / size) break;
            add(Describe(process_,L"[" + std::to_wstring(i) + L"]",module,element,variable.address + i * size));
        }
        return result;
    }
    if (tag != udt_tag || !variable.address) return result;
    const auto children = TypeInfo<DWORD>(process_,module,type,TI_GET_CHILDRENCOUNT);
    if (!children || children > 65536) return result;
    // One bounded metadata lookup, then page only actual instance fields/base classes.
    const auto bytes = sizeof(TI_FINDCHILDREN_PARAMS) + (children - 1) * sizeof(ULONG);
    auto storage = std::make_unique<std::byte[]>(bytes);
    auto* fields = reinterpret_cast<TI_FINDCHILDREN_PARAMS*>(storage.get());
    fields->Count = children; fields->Start = 0;
    if (!::SymGetTypeInfo(process_,module,type,TI_FINDCHILDREN,fields)) return result;
    size_t index = 0;
    for (DWORD i = 0; i < children && result.size() < count; ++i) {
        const auto child = fields->ChildId[i];
        const auto child_tag = TypeInfo<DWORD>(process_,module,child,TI_GET_SYMTAG);
        if (child_tag == data_tag && TypeInfo<DWORD>(process_,module,child,TI_GET_DATAKIND) != 7) continue;
        if (child_tag == base_class_tag && TypeInfo<BOOL>(process_,module,child,TI_GET_VIRTUALBASECLASS)) continue;
        if (child_tag != data_tag && child_tag != base_class_tag) continue;
        DWORD bit = 0;
        if (child_tag == data_tag && ::SymGetTypeInfo(process_,module,child,TI_GET_BITPOSITION,&bit)) continue;
        DWORD offset = 0;
        if (!::SymGetTypeInfo(process_,module,child,TI_GET_OFFSET,&offset) || offset > UINT64_MAX - variable.address) continue;
        const auto child_type = TypeInfo<ULONG>(process_,module,child,TI_GET_TYPEID);
        if (!child_type || index++ < start) continue;
        auto name = TypeName(process_,module,child);
        if (name.empty()) name = TypeName(process_,module,child_type);
        if (name.empty()) name = L"<member>";
        add(Describe(process_,std::move(name),module,child_type,variable.address + offset));
    }
    return result;
}

NativeLocal LiveCapture::SetNativeValue(const NativeLocal& variable, std::wstring_view value) {
    if (!StoppedThread() || !symbols_ || !variable.address || (!variable.type && !variable.codeview_type))
        throw std::runtime_error("Only memory-backed native scalar variables are editable.");
    auto cvtype = variable.codeview_type;
    if (const auto* pdb = cvtype ? NativePdb(variable.module) : nullptr) {
        if (const auto type = pdb->Type(cvtype); type && type->kind == PdbTypeKind::Scalar) cvtype = type->element;
    }
    if (const auto raw = CvSimpleType(cvtype)) {
        const auto bits = ParseScalarBits(value,raw->kind,raw->size*8);
        if (!bits) throw std::runtime_error("Value does not fit the native variable type.");
        std::string bytes(raw->size,'\0');
        for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>(*bits >> (i*8));
        if (WriteMemory(variable.address,bytes,false) != bytes.size()) throw std::runtime_error("Could not set native variable.");
        auto result = DescribeSimple(process_,variable.name,variable.module,variable.type,cvtype,variable.address,{});
        result.codeview_type = variable.codeview_type;
        result.thread = variable.thread;
        return result;
    }
    const auto tag = TypeInfo<DWORD>(process_,variable.module,variable.type,TI_GET_SYMTAG);
    const auto basic = TypeInfo<DWORD>(process_,variable.module,variable.type,TI_GET_BASETYPE);
    const auto length = TypeInfo<DWORD64>(process_,variable.module,variable.type,TI_GET_LENGTH);
    if (tag != base_type_tag && tag != pointer_tag) throw std::runtime_error("Aggregate, enum and register variables are not editable.");
    if (length != 1 && length != 2 && length != 4 && length != 8) throw std::runtime_error("Unsupported native scalar size.");
    ScalarKind kind;
    if (tag == pointer_tag || basic == 7 || basic == 14 || basic == 2 || basic == 3) kind = ScalarKind::Unsigned;
    else if (basic == 6 || basic == 13) kind = ScalarKind::Signed;
    else if (basic == 10) kind = ScalarKind::Boolean;
    else if (basic == 8) kind = ScalarKind::Float;
    else throw std::runtime_error("Unsupported native scalar type.");
    const auto bits = ParseScalarBits(value,kind,static_cast<unsigned>(length*8));
    if (!bits) throw std::runtime_error("Value does not fit the native variable type.");
    std::string bytes(static_cast<size_t>(length),'\0');
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>(*bits >> (i*8));
    if (WriteMemory(variable.address,bytes,false) != bytes.size()) throw std::runtime_error("Could not set native variable.");
    auto result = Describe(process_,variable.name,variable.module,variable.type,variable.address); result.thread = variable.thread; return result;
}

} // namespace winand::devtools
