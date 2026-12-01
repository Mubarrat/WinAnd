#include "live_capture.h"
#include <dbghelp.h>
#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cwchar>
#include <cstring>

namespace winand::devtools {
std::vector<NativeInstruction> LiveCapture::Disassemble(DWORD64 address, unsigned count) const {
    wchar_t path[32768]{};
    const DWORD length = ::GetEnvironmentVariableW(L"WINAND_LLVM_DISASSEMBLER", path, std::size(path));
    std::filesystem::path decoder_path;
    if (length) {
        if (length >= std::size(path) || !std::filesystem::path(path).is_absolute())
            throw std::runtime_error("WINAND_LLVM_DISASSEMBLER must be an absolute DLL path.");
        decoder_path = path;
    } else {
        const auto executable_length = ::GetModuleFileNameW(nullptr, path, std::size(path));
        if (!executable_length || executable_length >= std::size(path))
            throw std::runtime_error("Could not locate the adapter directory.");
        decoder_path = std::filesystem::path(path).parent_path() / L"LLVM-C.dll";
    }
    struct Library {
        HMODULE handle;
        ~Library() { if (handle) ::FreeLibrary(handle); }
    } library{::LoadLibraryExW(decoder_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)};
    if (!library.handle) throw std::runtime_error("Could not load LLVM-C.dll.");

    using Initialize = void (*)();
    using Create = void* (*)(const char*, void*, int, void*, void*);
    using Dispose = void (*)(void*);
    using Decode = size_t (*)(void*, uint8_t*, uint64_t, uint64_t, char*, size_t);
    const auto create = reinterpret_cast<Create>(::GetProcAddress(library.handle, "LLVMCreateDisasm"));
    const auto dispose = reinterpret_cast<Dispose>(::GetProcAddress(library.handle, "LLVMDisasmDispose"));
    const auto decode = reinterpret_cast<Decode>(::GetProcAddress(library.handle, "LLVMDisasmInstruction"));
    if (!create || !dispose || !decode) throw std::runtime_error("LLVM disassembly exports are unavailable.");
    for (const auto* name : {"LLVMInitializeX86TargetInfo", "LLVMInitializeX86Target",
                             "LLVMInitializeX86TargetMC", "LLVMInitializeX86Disassembler"}) {
        const auto initialize = reinterpret_cast<Initialize>(::GetProcAddress(library.handle, name));
        if (!initialize) throw std::runtime_error("LLVM x86 target is unavailable.");
        initialize();
    }

    struct Decoder {
        void* handle;
        Dispose dispose;
        ~Decoder() { if (handle) dispose(handle); }
    } decoder{create("x86_64-pc-windows-msvc", nullptr, 0, nullptr, nullptr), dispose};
    if (!decoder.handle) throw std::runtime_error("Could not initialize LLVM disassembly.");

    std::vector<NativeInstruction> instructions;
    for (unsigned index = 0; index < count; ++index) {
        uint8_t bytes[15]{};
        SIZE_T available = 0;
        const auto* source = reinterpret_cast<const void*>(address);
        if (!::ReadProcessMemory(process_, source, bytes, sizeof(bytes), &available) && !available) {
            if (!::ReadProcessMemory(process_, source, bytes, 1, &available)) available = 0;
        }
        char text[256]{};
        const auto length = available ? decode(decoder.handle, bytes, available, address, text, sizeof(text)) : 0;
        instructions.push_back({address, length ? text : "<unavailable>"});
        if (UINT64_MAX - address < (length ? length : 1)) break;
        address += length ? length : 1;
    }
    return instructions;
}


} // namespace winand::devtools
