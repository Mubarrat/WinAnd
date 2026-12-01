#include "live_capture.h"
#include "encoding.h"
#include <dbghelp.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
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
void LiveCapture::CleanupSymbols() noexcept {
    source_validation_.clear();
    pdb_locations_.clear();
    pdb_sections_.clear();
    if (symbols_) ::SymCleanup(process_);
    symbols_ = false;
}

void LiveCapture::LoadSymbols(HANDLE file, DWORD64 base) {
    source_validation_.clear();
    pdb_locations_.erase(base);
    pdb_sections_.erase(base);
    wchar_t path[32768]{};
    const DWORD length = file && file != INVALID_HANDLE_VALUE ? ::GetFinalPathNameByHandleW(file, path, static_cast<DWORD>(std::size(path)), FILE_NAME_NORMALIZED) : 0;
    std::wstring image = length && length < std::size(path) ? std::wstring(path, length) : L"";
    if (image.starts_with(L"\\\\?\\UNC\\")) image = L"\\\\" + image.substr(8);
    else if (image.starts_with(L"\\\\?\\")) image.erase(0, 4);
    modules_[base] = image;
    if (!symbols_) return;
    if (!image.empty()) {
        const auto folder = std::filesystem::path(image).parent_path().wstring();
        const auto token = L";" + folder + L";";
        if (!folder.empty() && (L";" + symbol_path_ + L";").find(token) == std::wstring::npos) {
            symbol_path_ += L";" + folder;
            ::SymSetSearchPathW(process_, symbol_path_.c_str());
        }
    }
    ::SymLoadModuleExW(process_, image.empty() ? file : nullptr, image.empty() ? nullptr : image.c_str(), nullptr, base, 0, nullptr, 0);
}


// PDB matching the PE does not imply that an on-disk source file matches the PDB.
// Old system DbgHelp versions may not expose the optional checksum API.
bool LiveCapture::MatchesSource(DWORD64 module, const std::wstring& recorded, const std::wstring& mapped, bool require_checksum, const PdbSourceLine* raw) const {
    std::error_code ec;
    const auto modified = std::filesystem::last_write_time(mapped, ec);
    if (ec) return false;
    const auto size = std::filesystem::file_size(mapped, ec);
    if (ec) return false;
    const auto key = std::make_tuple(module, recorded, mapped, require_checksum,
        raw ? static_cast<unsigned>(raw->checksum_kind) : 0u, raw ? raw->checksum : std::vector<uint8_t>{});
    if (const auto found = source_validation_.find(key); found != source_validation_.end() &&
        found->second.modified == modified && found->second.size == size) return found->second.matches;
    const auto verify = [&]() {
        using Checksum = BOOL (WINAPI*)(HANDLE, ULONG64, PCWSTR, DWORD*, BYTE*, DWORD, DWORD*);
        const auto library = ::GetModuleHandleW(L"dbghelp.dll");
        const auto checksum = library ? reinterpret_cast<Checksum>(::GetProcAddress(library, "SymGetSourceFileChecksumW")) : nullptr;
        DWORD kind = 0, length = 0;
        std::array<BYTE, 64> expected{}, actual{};
        if (raw && !raw->checksum.empty() && raw->checksum.size() <= expected.size()) {
            kind = raw->checksum_kind; length = static_cast<DWORD>(raw->checksum.size());
            std::copy(raw->checksum.begin(),raw->checksum.end(),expected.begin());
        } else if (!checksum || !checksum(process_, module, recorded.c_str(), &kind, expected.data(),
                      static_cast<DWORD>(expected.size()), &length) || !length) return !require_checksum;
        // CodeView checksum types: MD5, SHA-1, SHA-256. Also accept CryptoAPI IDs.
        const wchar_t* name = nullptr;
        if (kind == 1 || kind == 0x8003) name = BCRYPT_MD5_ALGORITHM;
        else if (kind == 2 || kind == 0x8004) name = BCRYPT_SHA1_ALGORITHM;
        else if (kind == 3 || kind == 0x800c) name = BCRYPT_SHA256_ALGORITHM;
        if (!name) return !require_checksum;
        if (length > actual.size() || size > 64 * 1024 * 1024ULL) return false;
        std::ifstream source(std::filesystem::path(mapped), std::ios::binary);
        if (!source) return false;
        std::vector<unsigned char> bytes(static_cast<size_t>(size));
        if (size && !source.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) return false;
        if (source.peek() != std::char_traits<char>::eof()) return false;
        BCRYPT_ALG_HANDLE algorithm{};
        if (::BCryptOpenAlgorithmProvider(&algorithm, name, nullptr, 0) < 0) return false;
        const auto status = ::BCryptHash(algorithm, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), actual.data(), length);
        ::BCryptCloseAlgorithmProvider(algorithm, 0);
        return status >= 0 && std::equal(expected.begin(), expected.begin() + length, actual.begin());
    };
    const bool matches = verify();
    if (source_validation_.size() >= 8192) source_validation_.clear();
    source_validation_.insert_or_assign(key, SourceValidation{modified, size, matches});
    return matches;
}

std::optional<std::wstring> LiveCapture::ResolveRecordedSource(DWORD64 module, const std::wstring& recorded, const PdbSourceLine* raw) const {
    if (const auto mapped = source_paths_.Existing(recorded)) {
        if (MatchesSource(module, recorded, *mapped, false, raw)) return mapped;
        return {}; // An explicit or existing source with a wrong checksum is not silently substituted.
    }
    if (source_paths_.Map(recorded).empty()) return {};
    std::optional<std::wstring> match;
    for (const auto& candidate : source_paths_.Candidates(recorded)) {
        if (!MatchesSource(module, recorded, candidate, true, raw)) continue;
        if (match && !SourcePaths::Equal(*match, candidate)) return {};
        match = candidate;
    }
    return match;
}

namespace {
struct LineQuery {
    DWORD line;
    std::vector<std::pair<DWORD64, std::wstring>> records;
    bool failed = false;
};
BOOL CALLBACK CollectLine(PSRCCODEINFOW line, PVOID data) {
    auto& query = *static_cast<LineQuery*>(data);
    if (!line || line->LineNumber != query.line || !line->Address) return TRUE;
    try {
        if (query.records.size() >= 4096) { query.failed = true; return FALSE; }
        query.records.emplace_back(line->Address, line->FileName);
    } catch (...) { query.failed = true; return FALSE; }
    return TRUE;
}
}

std::vector<DWORD64> LiveCapture::ResolveSourceLines(const std::wstring& path, DWORD line) const {
    if (!StoppedThread() || !symbols_ || !line) return {};
    const auto expected = source_paths_.Existing(path);
    if (!expected) return {};
    const auto filename = std::filesystem::path(*expected).filename().wstring();
    std::set<DWORD64> results;
    for (const auto& [module, image] : modules_) {
        // First collect full recorded paths from the PDB. Never accept a basename match alone.
        LineQuery query{line};
        const auto pattern = L"*" + filename;
        ::SymEnumLinesW(process_, module, nullptr, pattern.c_str(), CollectLine, &query);
        const auto reversed = source_paths_.Map(path, true);
        const auto recorded_name = std::filesystem::path(reversed).filename().wstring();
        if (!recorded_name.empty() && !SourcePaths::Equal(filename, recorded_name)) {
            const auto alternate = L"*" + recorded_name;
            ::SymEnumLinesW(process_, module, nullptr, alternate.c_str(), CollectLine, &query);
        }
        if (query.failed) query.records.clear();
        std::map<DWORD64, DWORD64> by_function;
        const auto bind = [&](DWORD64 address) {
            if (::SymGetModuleBase64(process_, address) != module) return;
            const auto location = NativeSource(address);
            if (!location || location->second != line || !SourcePaths::Equal(SourcePaths::Normalize(location->first), SourcePaths::Normalize(*expected))) return;
            alignas(SYMBOL_INFOW) unsigned char storage[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)]{};
            auto* sym = reinterpret_cast<PSYMBOL_INFOW>(storage);
            sym->SizeOfStruct = sizeof(SYMBOL_INFOW); sym->MaxNameLen = 1024;
            DWORD64 displacement = 0;
            const auto function = ::SymFromAddrW(process_, address, &displacement, sym) && (sym->Flags & SYMFLAG_FUNCTION) ? sym->Address : address;
            auto [entry, inserted] = by_function.try_emplace(function, address);
            if (!inserted) entry->second = (std::min)(entry->second, address);
        };
        for (const auto& [address, recorded] : query.records) bind(address);
        // DbgHelp's filename search may omit compilands or relocated sources.
        // Fall back to the PDB's own C13 statement addresses.
        if (by_function.empty()) if (const auto* pdb = NativePdb(module)) {
            const auto& sections = NativePeSections(module);
            for (const auto& name : {filename,recorded_name}) {
                if (name.empty()) continue;
                for (const auto& entry : pdb->Addresses(winand::encode_text(name,winand::Encoding::Utf8),line)) {
                    if (!entry.section || entry.section > sections.size()) continue;
                    const auto [rva,size] = sections[entry.section-1];
                    if (entry.offset >= size || uint64_t(rva)+entry.offset > UINT64_MAX-module) continue;
                    bind(module+rva+entry.offset);
                }
            }
        }
        for (const auto& [function, address] : by_function) results.insert(address);
        if (!by_function.empty()) continue;
        // Older DbgHelp builds may not enumerate lines for some PDBs. Retain a
        // module-scoped lookup, with the same address-to-line verification.
        const auto name = std::filesystem::path(image).stem().wstring();
        auto mapped = source_paths_.Map(path, true);
        auto native = mapped; std::replace(native.begin(), native.end(), L'/', L'\\');
        for (const auto& candidate : {path, mapped, native}) {
            if (candidate.empty()) continue;
            IMAGEHLP_LINEW64 info{}; info.SizeOfStruct = sizeof(info); LONG displacement = 0;
            if (!::SymGetLineFromNameW64(process_, name.empty() ? nullptr : name.c_str(), candidate.c_str(), line, &displacement, &info)) {
                info = {}; info.SizeOfStruct = sizeof(info);
                if (!::SymGetLineFromNameW64(process_, nullptr, candidate.c_str(), line, &displacement, &info)) continue;
            }
            if (!info.FileName || info.LineNumber != line || !info.Address) continue;
            const auto address = info.Address;
            if (::SymGetModuleBase64(process_, address) != module) continue;
            const auto location = NativeSource(address);
            if (location && location->second == line && SourcePaths::Equal(SourcePaths::Normalize(location->first), SourcePaths::Normalize(*expected))) results.insert(address);
        }
    }
    return {results.begin(), results.end()};
}

std::optional<DWORD64> LiveCapture::ResolveSourceLine(const std::wstring& path, DWORD line) const {
    const auto locations = ResolveSourceLines(path, line);
    return locations.empty() ? std::nullopt : std::optional<DWORD64>{locations.front()};
}


std::optional<std::pair<std::wstring, DWORD>> LiveCapture::NativeSource(DWORD64 address) const {
    if (!symbols_ || !address) return {};
    IMAGEHLP_LINEW64 location{}; location.SizeOfStruct = sizeof(location);
    DWORD displacement = 0;
    const bool found = ::SymGetLineFromAddrW64(process_, address, &displacement, &location) &&
        location.FileName && location.LineNumber && location.Address <= address;
    // Copy immediately: DbgHelp owns the filename buffer and subsequent calls may overwrite it.
    const std::wstring recorded = found ? location.FileName : L"";
    const auto line = location.LineNumber;
    const auto line_address = location.Address;
    const auto module = ::SymGetModuleBase64(process_, address);
    if (!module) return {};
    // A C13 record has an explicit contribution boundary, unlike the nearest
    // line returned by DbgHelp. Prefer it for the physical frame when present.
    if (const auto raw = NativePdbLine(address)) {
        const auto file = winand::decode_text(raw->file);
        if (const auto mapped = ResolveRecordedSource(module,file,&*raw)) return std::make_pair(*mapped,raw->line);
        return {}; // Known line, but the local source is missing or does not match.
    }
    if (!found) return {};
    if (!module || module != ::SymGetModuleBase64(process_, line_address)) return {};
    // Reject nearest-line results belonging to a different function.
    alignas(SYMBOL_INFOW) unsigned char storage[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)]{};
    auto* symbol = reinterpret_cast<PSYMBOL_INFOW>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFOW); symbol->MaxNameLen = 1024;
    DWORD64 distance = 0;
    if (::SymFromAddrW(process_, address, &distance, symbol) && (symbol->Flags & SYMFLAG_FUNCTION) &&
        (line_address < symbol->Address || (symbol->Size && distance >= symbol->Size))) return {};
    IMAGEHLP_MODULEW64 info{}; info.SizeOfStruct = sizeof(info);
    if (!::SymGetModuleInfoW64(process_, module, &info) || info.PdbUnmatched || info.DbgUnmatched) return {};
    if (const auto mapped = ResolveRecordedSource(module, recorded))
        return std::make_pair(*mapped, line);
    return {};
}


std::wstring LiveCapture::NativeFunction(DWORD64 address) const {
    auto guest = guest_modules_.upper_bound(address);
    if (guest != guest_modules_.begin()) {
        --guest;
        if (address - guest->first < guest->second.size) {
            if (const auto* symbols = GuestSymbols(guest->second)) if (const auto name = symbols->Name(address - guest->first)) return winand::decode_text(*name);
            return std::filesystem::path(guest->second.path).filename().wstring();
        }
    }
    if (!symbols_) return {};
    alignas(SYMBOL_INFOW) unsigned char storage[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
    symbol->MaxNameLen = 1024;
    DWORD64 displacement = 0;
    if (!::SymFromAddrW(process_, address, &displacement, symbol)) return {};
    return std::wstring(symbol->Name, symbol->NameLen);
}

std::vector<NativeFrame> LiveCapture::NativeFrames(DWORD id) const {
    const auto initial = NativeRegisters(id);
    auto context = initial;
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id ? id : StoppedThread()));
    std::vector<NativeFrame> frames{{initial.Rip, initial.Rsp, initial.Rbp, initial, true}};
    if (!symbols_ || !thread) return frames;
    STACKFRAME64 frame{};
    frame.AddrPC = {initial.Rip, 0, AddrModeFlat};
    frame.AddrStack = {initial.Rsp, 0, AddrModeFlat};
    frame.AddrFrame = {initial.Rbp, 0, AddrModeFlat};
    unsigned repeats = 0;
    for (unsigned attempt = 0; attempt < 128 && frames.size() < 64; ++attempt) {
        const auto before = context;
        if (!::StackWalk64(IMAGE_FILE_MACHINE_AMD64, process_, thread.get(), &frame, &context, nullptr,
            ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr) || !frame.AddrPC.Offset) break;
        const auto pc = frame.AddrPC.Offset, sp = frame.AddrStack.Offset;
        const auto& previous = frames.back();
        if (previous.pc == pc && previous.stack == sp) {
            if (frame.AddrFrame.Offset) frames.back().frame = frame.AddrFrame.Offset;
            if (++repeats >= 2) break;
            continue;
        }
        if (!sp || sp <= previous.stack) break; // do not invent frames from a broken unwind
        repeats = 0;
        const bool after_matches = context.Rip == pc && context.Rsp == sp;
        const bool before_matches = before.Rip == pc && before.Rsp == sp;
        auto registers = after_matches ? context : before_matches ? before : CONTEXT{};
        registers.Rip = pc; registers.Rsp = sp;
        frames.push_back({pc, sp, frame.AddrFrame.Offset, registers, after_matches || before_matches});
    }
    return frames;
}

std::vector<DWORD64> LiveCapture::NativeStack(DWORD id) const {
    std::vector<DWORD64> result;
    for (const auto& frame : NativeFrames(id)) result.push_back(frame.pc);
    return result;
}


std::optional<DWORD64> LiveCapture::ResolveFunction(const std::wstring& name) const {
    if (!StoppedThread() || name.empty() || name.size() > 1024) return {};
    // Guest functions use module!raw_ELF_symbol to avoid silently choosing
    // one of several identical or overloaded names.
    const auto split = name.find(L'!');
    if (split != name.npos) {
        std::optional<DWORD64> result;
        for (const auto& [base, module] : guest_modules_) {
            if (std::filesystem::path(module.path).filename().wstring() != name.substr(0,split)) continue;
            if (const auto* symbols = GuestSymbols(module)) {
                const auto relative = symbols->Address(winand::encode_text(name.substr(split+1),winand::Encoding::Utf8));
                if (relative && *relative < module.size) {
                    if (result && *result != base+*relative) return {};
                    result = base+*relative;
                }
            }
        }
        if (result) return result;
    }
    if (!symbols_) return {};
    alignas(SYMBOL_INFOW) unsigned char storage[sizeof(SYMBOL_INFOW) + 2048 * sizeof(wchar_t)]{};
    auto* symbol = reinterpret_cast<PSYMBOL_INFOW>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFOW); symbol->MaxNameLen = 2048;
    if (!::SymFromNameW(process_, name.c_str(), symbol) || !symbol->Address || !(symbol->Flags & SYMFLAG_FUNCTION)) return {};
    return symbol->Address;
}

std::vector<NativeModule> LiveCapture::NativeModules() const {
    std::vector<NativeModule> result;
    for (const auto& [base, path] : modules_) {
        NativeModule module{base, path};
        IMAGEHLP_MODULEW64 info{}; info.SizeOfStruct = sizeof(info);
        if (symbols_ && ::SymGetModuleInfoW64(process_, base, &info)) {
            module.size = info.ImageSize;
            module.pdb = info.LoadedPdbName;
            module.symbols = info.SymType == SymPdb || info.SymType == SymDia ? L"PDB loaded" :
                info.SymType == SymDeferred ? L"Deferred" : info.SymType == SymExport ? L"Exports only" : L"No PDB";
        } else module.symbols = L"No PDB";
        result.push_back(std::move(module));
    }
    for (const auto& [base, module] : guest_modules_) {
        const auto* symbols = GuestSymbols(module);
        result.push_back({base,module.path,module.size,symbols && !symbols->Empty() ? L"ELF symbols loaded" : L"No ELF symbols",L"",true});
    }
    return result;
}

namespace {
struct SymbolQuery {
    const std::wstring& filter;
    size_t offset, count, matched = 0;
    NativeSymbolPage page;
    bool failed = false;
};
BOOL CALLBACK CollectSymbol(PSYMBOL_INFOW symbol, ULONG, PVOID data) {
    auto& query = *static_cast<SymbolQuery*>(data);
    if (!symbol || !symbol->NameLen || symbol->NameLen > 1024 || !symbol->Address) return TRUE;
    try {
        const std::wstring_view name(symbol->Name, symbol->NameLen);
        if (!query.filter.empty() && name.find(query.filter) == name.npos) return TRUE;
        if (query.matched++ < query.offset) return TRUE;
        if (query.page.symbols.size() >= query.count) { query.page.more = true; return FALSE; }
        query.page.symbols.push_back({std::wstring(name), symbol->Address, symbol->Size, symbol->Flags});
        return TRUE;
    } catch (...) { query.failed = true; return FALSE; }
}
}
NativeSymbolPage LiveCapture::NativeSymbols(DWORD64 module, const std::wstring& filter, size_t offset, size_t count) const {
    if (!StoppedThread() || filter.size() > 256 || offset > 1000000 || !count || count > 128)
        throw std::runtime_error("Symbol enumeration requires a native stop and a bounded page.");
    if (const auto guest = guest_modules_.find(module); guest != guest_modules_.end()) {
        NativeSymbolPage result;
        const auto* symbols = GuestSymbols(guest->second);
        if (!symbols) return result;
        size_t matched = 0;
        for (const auto& symbol : symbols->Entries()) {
            if (symbol.address >= guest->second.size || symbol.address > UINT64_MAX - module) continue;
            if (symbol.name.size() > 1024) continue;
            const auto name = winand::decode_text(symbol.name);
            if (!filter.empty() && name.find(filter) == name.npos) continue;
            if (matched++ < offset) continue;
            if (result.symbols.size() >= count) { result.more = true; break; }
            result.symbols.push_back({name, module + symbol.address, symbol.size, 0});
        }
        return result;
    }
    if (!symbols_ || !modules_.count(module)) throw std::runtime_error("Unknown symbol module.");
    SymbolQuery query{filter, offset, count};
    ::SetLastError(ERROR_SUCCESS);
    const auto success = ::SymEnumSymbolsW(process_, module, nullptr, CollectSymbol, &query);
    if (query.failed || (!success && !query.page.more && ::GetLastError() != ERROR_SUCCESS))
        throw std::runtime_error("Could not enumerate module symbols.");
    return std::move(query.page);
}

namespace {
BOOL CALLBACK CollectSource(PSOURCEFILEW file,PVOID context) {
    auto& paths = *static_cast<std::set<std::wstring>*>(context);
    if (file && file->FileName && paths.size() < 4096) paths.emplace(file->FileName);
    return paths.size() < 4096 ? TRUE : FALSE;
}
}
std::vector<std::wstring> LiveCapture::NativeLoadedSources() const {
    std::set<std::wstring> existing;
    if (symbols_) for (const auto& [base, path] : modules_) {
        std::set<std::wstring> paths;
        ::SymEnumSourceFilesW(process_, base, nullptr, CollectSource, &paths);
        for (const auto& recorded : paths) {
            if (auto mapped = ResolveRecordedSource(base, recorded)) existing.insert(*mapped);
            if (existing.size() >= 4096) break;
        }
        if (existing.size() >= 4096) break;
    }
    return {existing.begin(),existing.end()};
}

} // namespace winand::devtools
