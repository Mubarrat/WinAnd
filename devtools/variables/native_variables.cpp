#include "live_capture.h"
#include "debug_values.h"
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
struct LocalSymbol { std::wstring name; DWORD64 module, offset, value; ULONG type, size, flags, reg; };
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
    default:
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
            sym->TypeIndex,sym->Size,sym->Flags,sym->Register});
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
} // namespace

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
    if (state.failed || (!enumerated && ::GetLastError() != ERROR_SUCCESS))
        throw std::runtime_error("Could not enumerate PDB locals for this frame.");
    std::vector<NativeLocal> result;
    for (const auto& sym : state.symbols) {
        DWORD64 address = 0;
        std::optional<DWORD64> immediate;
        const auto reg = [&]() -> std::optional<DWORD64> {
            if (sym.reg == 335) return frame.stack;
            if (sym.reg == 30006) return frame.frame ? std::optional<DWORD64>{frame.frame} : std::nullopt;
            // Volatile caller registers cannot reliably be reconstructed.
            if (depth && sym.reg != 329 && sym.reg != 332 && sym.reg != 333 && sym.reg != 334 &&
                !(sym.reg >= 340 && sym.reg <= 343)) return {};
            if (frame.registers_valid) return ReadCvRegister(frame.registers, sym.reg);
            return {};
        };
        if (sym.flags & (SYMFLAG_VALUEPRESENT | SYMFLAG_CONSTANT)) immediate = sym.value;
        else if (sym.flags & SYMFLAG_REGISTER) immediate = reg();
        else if (sym.flags & SYMFLAG_REGREL) { if (auto base = reg()) address = RelativeAddress(*base, sym.offset).value_or(0); }
        else if (sym.flags & SYMFLAG_FRAMEREL) address = RelativeAddress(frame.frame, sym.offset).value_or(0);
        else if (!(sym.flags & (SYMFLAG_TLSREL | SYMFLAG_ILREL))) address = sym.offset;
        auto local = Describe(process_,sym.name,sym.module ? sym.module : ::SymGetModuleBase64(process_,frame.pc),sym.type,address,immediate,sym.size);
        local.thread = id ? id : StoppedThread();
        if (!address && !immediate && local.value == L"<unavailable>")
            local.unavailable_reason = L"Location is not live or its register cannot be recovered for this frame";
        result.push_back(std::move(local));
    }
    return result;
}


std::vector<NativeLocal> LiveCapture::NativeChildren(const NativeLocal& variable, size_t start, size_t count) const {
    if (!StoppedThread() || !symbols_ || !variable.expandable || !variable.type || count > 1000 || start > 0x7fffffff)
        throw std::runtime_error("Invalid native variable expansion.");
    std::vector<NativeLocal> result;
    if (!count) return result;
    const auto add = [&](NativeLocal local) { local.thread = variable.thread; result.push_back(std::move(local)); };
    const auto module = variable.module;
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
    if (!StoppedThread() || !symbols_ || !variable.address || !variable.type)
        throw std::runtime_error("Only memory-backed native scalar variables are editable.");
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
