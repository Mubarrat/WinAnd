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
    if (symbols_) ::SymCleanup(process_);
    symbols_ = false;
}

void LiveCapture::LoadSymbols(HANDLE file, DWORD64 base) {
    source_validation_.clear();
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
bool LiveCapture::MatchesSource(DWORD64 module, const std::wstring& recorded, const std::wstring& mapped) const {
    std::error_code ec;
    const auto modified = std::filesystem::last_write_time(mapped, ec);
    if (ec) return false;
    const auto size = std::filesystem::file_size(mapped, ec);
    if (ec) return false;
    const auto key = std::make_tuple(module, recorded, mapped);
    if (const auto found = source_validation_.find(key); found != source_validation_.end() &&
        found->second.modified == modified && found->second.size == size) return found->second.matches;
    const auto verify = [&]() {
        using Checksum = BOOL (WINAPI*)(HANDLE, ULONG64, PCWSTR, DWORD*, BYTE*, DWORD, DWORD*);
        const auto library = ::GetModuleHandleW(L"dbghelp.dll");
        const auto checksum = library ? reinterpret_cast<Checksum>(::GetProcAddress(library, "SymGetSourceFileChecksumW")) : nullptr;
        if (!checksum) return true; // Legacy API: path validation only, no claim of checksum verification.
        DWORD kind = 0, length = 0;
        std::array<BYTE, 64> expected{}, actual{};
        if (!checksum(process_, module, recorded.c_str(), &kind, expected.data(),
                      static_cast<DWORD>(expected.size()), &length) || !length) return true;
        // CodeView checksum types: MD5, SHA-1, SHA-256. Also accept CryptoAPI IDs.
        const wchar_t* name = nullptr;
        if (kind == 1 || kind == 0x8003) name = BCRYPT_MD5_ALGORITHM;
        else if (kind == 2 || kind == 0x8004) name = BCRYPT_SHA1_ALGORITHM;
        else if (kind == 3 || kind == 0x800c) name = BCRYPT_SHA256_ALGORITHM;
        if (!name) return true;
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

std::optional<DWORD64> LiveCapture::ResolveSourceLine(const std::wstring& path, DWORD line) const {
    if (!StoppedThread()) return std::nullopt;
    if (!symbols_) return {};
    const auto build_path = source_paths_.Map(path, true);
    std::optional<DWORD64> result;
    auto native_build = build_path; std::replace(native_build.begin(),native_build.end(),L'/',L'\\');
    for (const auto& candidate : {path, build_path, native_build}) {
        if (candidate.empty()) continue;
        IMAGEHLP_LINEW64 location{}; location.SizeOfStruct = sizeof(location);
        LONG displacement = 0;
        if (!::SymGetLineFromNameW64(process_, nullptr, candidate.c_str(), line, &displacement, &location) ||
            location.LineNumber != line || !location.Address || !location.FileName) continue;
        const auto actual = source_paths_.Existing(location.FileName);
        const auto expected = source_paths_.Existing(path);
        if (!actual || !expected || !SourcePaths::Equal(SourcePaths::Normalize(*actual), SourcePaths::Normalize(*expected))) continue;
        // Round-trip through the address lookup: a breakpoint must not be reported
        // verified when the address actually maps to a different file or line.
        const auto address = location.Address;
        const auto resolved = NativeSource(address);
        if (!resolved || resolved->second != line || !SourcePaths::Equal(
            SourcePaths::Normalize(resolved->first), SourcePaths::Normalize(*expected))) continue;
        if (result && *result != address) return {};
        result = address;
    }
    return result;
}


std::optional<std::pair<std::wstring, DWORD>> LiveCapture::NativeSource(DWORD64 address) const {
    if (!symbols_ || !address) return {};
    IMAGEHLP_LINEW64 location{}; location.SizeOfStruct = sizeof(location);
    DWORD displacement = 0;
    if (!::SymGetLineFromAddrW64(process_, address, &displacement, &location) ||
        !location.FileName || !location.LineNumber || location.Address > address) return {};
    // Copy immediately: DbgHelp owns the filename buffer and subsequent calls may overwrite it.
    const std::wstring recorded(location.FileName);
    const auto line = location.LineNumber;
    const auto line_address = location.Address;
    const auto module = ::SymGetModuleBase64(process_, address);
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
    if (const auto mapped = source_paths_.Existing(recorded); mapped && MatchesSource(module, recorded, *mapped))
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
BOOL CALLBACK CollectSource(PSOURCEFILEW file,PVOID context) {
    auto& paths = *static_cast<std::set<std::wstring>*>(context);
    if (file && file->FileName && paths.size() < 4096) paths.emplace(file->FileName);
    return paths.size() < 4096 ? TRUE : FALSE;
}
}
std::vector<std::wstring> LiveCapture::NativeLoadedSources() const {
    std::set<std::wstring> paths;
    if (symbols_) for (const auto& [base,path] : modules_) {
        if (paths.size() >= 4096) break;
        ::SymEnumSourceFilesW(process_,base,nullptr,CollectSource,&paths);
    }
    std::set<std::wstring> existing;
    for (const auto& path : paths) if (auto mapped = source_paths_.Existing(path)) existing.insert(*mapped);
    return {existing.begin(),existing.end()};
}

} // namespace winand::devtools
