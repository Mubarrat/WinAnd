#include "live_capture.h"
#include <dbghelp.h>
#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cwchar>
#include <cstring>

namespace winand::devtools {
std::vector<NativeInstruction> LiveCapture::Disassemble(DWORD64 address, unsigned count) const {
    // LLVM maintains process-wide target registries and may install CRT/FLS
    // callbacks. Keep the DLL loaded for the lifetime of the adapter.
    struct Api {
        using Create = void* (*)(const char*, void*, int, void*, void*);
        using Dispose = void (*)(void*);
        using Decode = size_t (*)(void*, uint8_t*, uint64_t, uint64_t, char*, size_t);
        Create create; Dispose dispose; Decode decode;
    };
    static const Api api = [] {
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
        const auto create = reinterpret_cast<Api::Create>(::GetProcAddress(library.handle, "LLVMCreateDisasm"));
        const auto dispose = reinterpret_cast<Api::Dispose>(::GetProcAddress(library.handle, "LLVMDisasmDispose"));
        const auto decode = reinterpret_cast<Api::Decode>(::GetProcAddress(library.handle, "LLVMDisasmInstruction"));
        if (!create || !dispose || !decode) throw std::runtime_error("LLVM disassembly exports are unavailable.");
        std::vector<Initialize> initializers;
        for (const auto* name : {"LLVMInitializeX86TargetInfo", "LLVMInitializeX86Target",
                                 "LLVMInitializeX86TargetMC", "LLVMInitializeX86Disassembler"}) {
            const auto initialize = reinterpret_cast<Initialize>(::GetProcAddress(library.handle, name));
            if (!initialize) throw std::runtime_error("LLVM x86 target is unavailable.");
            initializers.push_back(initialize);
        }

        // Do not FreeLibrary after LLVM initialization. The operating system
        // releases the module at process termination.
        library.handle = nullptr;
        for (auto initialize : initializers) initialize();
        return Api{create, dispose, decode};
    }();

    struct Decoder {
        void* handle;
        Api::Dispose dispose;
        ~Decoder() { if (handle) dispose(handle); }
    } decoder{api.create("x86_64-pc-windows-msvc", nullptr, 0, nullptr, nullptr), api.dispose};
    if (!decoder.handle) throw std::runtime_error("Could not initialize LLVM disassembly.");

    std::vector<NativeInstruction> instructions;
    for (unsigned index = 0; index < count; ++index) {
        // ReadMemory hides our installed INT3 bytes from the decoder.
        auto bytes = ReadMemory(address, address > UINT64_MAX - 14 ? static_cast<size_t>(UINT64_MAX - address + 1) : size_t{15});
        const auto available = bytes.size();
        char text[256]{};
        const auto length = available ? api.decode(decoder.handle, reinterpret_cast<uint8_t*>(bytes.data()), available, address, text, sizeof(text)) : 0;
        instructions.push_back({address, length ? text : "<unavailable>"});
        if (UINT64_MAX - address < (length ? length : 1)) break;
        address += length ? length : 1;
    }
    return instructions;
}


} // namespace winand::devtools
