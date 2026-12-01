#include "live_capture.h"

#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <algorithm>
#include <stdexcept>
#include <memory>

namespace winand::devtools {
namespace {

struct HandleCloser {
    void operator()(HANDLE handle) const noexcept { ::CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, HandleCloser>;

struct AttributeList {
    AttributeList() {
        SIZE_T bytes = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage = std::make_unique<std::byte[]>(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
        if (!::InitializeProcThreadAttributeList(list, 1, 0, &bytes))
            throw std::runtime_error("Could not initialize launch handle inheritance.");
    }
    ~AttributeList() { ::DeleteProcThreadAttributeList(list); }

    std::unique_ptr<std::byte[]> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
};

} // namespace

LiveCapture::~LiveCapture() {
    if (native_debug_ && running_) {
        RestoreSourceBreakpoint();
        if (debug_stop_) SetInstructionBreakpoint(0);
        ContinueDebugStop();
        ::DebugActiveProcessStop(pid_);
    }
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
}

void LiveCapture::Launch(const std::filesystem::path& path, bool native_debug, unsigned short java_port) {
    if (running_) throw std::runtime_error("A launch is already running.");
    const auto executable = std::filesystem::absolute(path);
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!::CreatePipe(&read, &write, &security, 0))
        throw std::runtime_error("Could not create the diagnostics pipe.");
    Handle reader(read), writer(write);
    if (!::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0))
        throw std::runtime_error("Could not protect the diagnostics pipe.");
    const HANDLE null_handle = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                            &security, OPEN_EXISTING, 0, nullptr);
    if (null_handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not open NUL for launch input.");
    Handle input(null_handle);
    AttributeList attributes;
    HANDLE inherited[]{write, null_handle};
    if (!::UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherited, sizeof(inherited), nullptr, nullptr))
        throw std::runtime_error("Could not set the launch handle list.");

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = null_handle;
    startup.StartupInfo.hStdOutput = write;
    startup.StartupInfo.hStdError = write;
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION process{};
    auto command = L"\"" + executable.wstring() + L"\"";
    std::wstring environment;
    if (java_port) {
        struct Environment {
            wchar_t* entries = ::GetEnvironmentStringsW();
            ~Environment() { if (entries) ::FreeEnvironmentStringsW(entries); }
        } inherited_environment;
        if (!inherited_environment.entries) throw std::runtime_error("Could not read launch environment.");
        constexpr auto key = L"WINAND_ART_JDWP_PORT=";
        const auto setting = std::wstring(key) + std::to_wstring(java_port);
        bool inserted = false;
        const auto append = [&](const wchar_t* value) {
            environment.append(value);
            environment.push_back(L'\0');
        };
        for (auto entry = inherited_environment.entries; *entry; entry += std::wcslen(entry) + 1) {
            if (_wcsnicmp(entry, key, std::wcslen(key)) == 0) continue;
            if (!inserted && _wcsicmp(entry, setting.c_str()) > 0) {
                append(setting.c_str());
                inserted = true;
            }
            append(entry);
        }
        if (!inserted) append(setting.c_str());
    }
    const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW |
        (java_port ? CREATE_UNICODE_ENVIRONMENT : 0) |
        (native_debug ? DEBUG_ONLY_THIS_PROCESS : 0);
    if (!::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        flags, java_port ? environment.data() : nullptr,
                        executable.parent_path().c_str(), &startup.StartupInfo, &process)) {
        const auto error = ::GetLastError();
        throw std::runtime_error("Could not launch the executable (Windows error " + std::to_string(error) + ").");
    }

    if (native_debug) ::DebugSetProcessKillOnExit(FALSE);
    ::CloseHandle(process.hThread);
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
    pipe_ = reader.release();
    process_ = process.hProcess;
    owns_launch_ = true;
    pid_ = process.dwProcessId;
    source_breakpoint_ = 0;
    exit_code_ = 0;
    running_ = true;
    truncated_ = false;
    output_.clear();
    native_debug_ = entry_pending_ = native_debug;
    debug_stop_.reset();
    stepping_thread_ = breakpoint_thread_ = 0;
    breakpoint_stop_ = false;
}

std::optional<DEBUG_EVENT> LiveCapture::PollDebugStop() {
    if (!native_debug_ || !running_ || debug_stop_) return std::nullopt;
    for (int index = 0; index < 32; ++index) {
        DEBUG_EVENT event{};
        if (!::WaitForDebugEvent(&event, 0)) break;
        DWORD disposition = DBG_CONTINUE;
        if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT && event.u.CreateProcessInfo.hFile)
            ::CloseHandle(event.u.CreateProcessInfo.hFile);
        if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile)
            ::CloseHandle(event.u.LoadDll.hFile);
        if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
            if (entry_pending_ && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                entry_pending_ = false;
                debug_stop_ = event;
                return debug_stop_;
            }
            if (source_breakpoint_ && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT &&
                reinterpret_cast<DWORD64>(event.u.Exception.ExceptionRecord.ExceptionAddress) == source_breakpoint_) {
                Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, event.dwThreadId));
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL;
                const auto address = source_breakpoint_;
                if (thread && ::GetThreadContext(thread.get(), &context) && RestoreSourceBreakpoint()) {
                    context.Rip = address;
                    if (::SetThreadContext(thread.get(), &context)) {
                        breakpoint_stop_ = true;
                        debug_stop_ = event;
                        return debug_stop_;
                    }
                }
            }
            if (event.dwThreadId == breakpoint_thread_ &&
                event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP) {
                Handle thread(::OpenThread(THREAD_GET_CONTEXT, FALSE, event.dwThreadId));
                CONTEXT context{};
                context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (thread && ::GetThreadContext(thread.get(), &context) && (context.Dr6 & 1)) {
                    breakpoint_stop_ = true;
                    debug_stop_ = event;
                    return debug_stop_;
                }
            }
            if (event.dwThreadId == stepping_thread_ &&
                event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP) {
                stepping_thread_ = 0;
                debug_stop_ = event;
                return debug_stop_;
            }
            disposition = DBG_EXCEPTION_NOT_HANDLED;
        }
        ::ContinueDebugEvent(event.dwProcessId, event.dwThreadId, disposition);
        if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) break;
    }
    return std::nullopt;
}

bool LiveCapture::ContinueDebugStop(bool single_step) noexcept {
    if (!debug_stop_) return false;
    const DWORD thread_id = debug_stop_->dwThreadId;
    Handle thread;
    CONTEXT original{};
    if (single_step || breakpoint_stop_) {
        thread.reset(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, thread_id));
        original.ContextFlags = CONTEXT_CONTROL;
        if (!thread || !::GetThreadContext(thread.get(), &original)) return false;
        auto context = original;
        if (single_step) context.EFlags |= 0x100;
        if (breakpoint_stop_) context.EFlags |= 0x10000;
        if (!::SetThreadContext(thread.get(), &context)) return false;
    }
    if (!::ContinueDebugEvent(debug_stop_->dwProcessId, thread_id, DBG_CONTINUE)) {
        if (thread) ::SetThreadContext(thread.get(), &original);
        return false;
    }
    stepping_thread_ = single_step ? thread_id : 0;
    breakpoint_stop_ = false;
    debug_stop_.reset();
    return true;
}

std::optional<DWORD64> LiveCapture::ResolveSourceLine(const std::wstring& path, DWORD line) const {
    if (!StoppedThread()) return std::nullopt;
    const auto options = ::SymGetOptions();
    ::SymSetOptions(options | SYMOPT_LOAD_LINES);
    const bool initialized = ::SymInitializeW(process_, nullptr, TRUE) != FALSE;
    IMAGEHLP_LINEW64 location{};
    location.SizeOfStruct = sizeof(location);
    LONG displacement = 0;
    const bool found = initialized && ::SymGetLineFromNameW64(
        process_, nullptr, path.c_str(), line, &displacement, &location) && location.LineNumber == line;
    if (initialized) ::SymCleanup(process_);
    ::SymSetOptions(options);
    if (!found || !location.Address) return std::nullopt;
    return location.Address;
}

bool LiveCapture::RestoreSourceBreakpoint() noexcept {
    if (!source_breakpoint_) return true;
    auto* target = reinterpret_cast<void*>(source_breakpoint_);
    if (!::WriteProcessMemory(process_, target, &source_byte_, 1, nullptr)) return false;
    ::FlushInstructionCache(process_, target, 1);
    source_breakpoint_ = 0;
    return true;
}

bool LiveCapture::SetInstructionBreakpoint(DWORD64 address, bool source) noexcept {
    if (!StoppedThread() || !RestoreSourceBreakpoint()) return false;
    if (source && address) {
        if (breakpoint_thread_ && !SetInstructionBreakpoint(0)) return false;
        auto* target = reinterpret_cast<void*>(address);
        const unsigned char trap = 0xcc;
        if (!::ReadProcessMemory(process_, target, &source_byte_, 1, nullptr) || source_byte_ == trap ||
            !::WriteProcessMemory(process_, target, &trap, 1, nullptr)) return false;
        source_breakpoint_ = address;
        ::FlushInstructionCache(process_, target, 1);
        return true;
    }
    if (!address && !breakpoint_thread_) return true;
    const DWORD thread_id = breakpoint_thread_ ? breakpoint_thread_ : StoppedThread();
    if (!StoppedThread() || !thread_id) return false;
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, thread_id));
    CONTEXT context{};
    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!thread || !::GetThreadContext(thread.get(), &context)) return false;
    if (!breakpoint_thread_ && (context.Dr7 & 3)) return false;
    context.Dr0 = address;
    context.Dr6 &= ~1ULL;
    context.Dr7 &= ~0xf0003ULL;
    if (address) context.Dr7 |= 1;
    if (!::SetThreadContext(thread.get(), &context)) return false;
    breakpoint_thread_ = address ? thread_id : 0;
    return true;
}

CONTEXT LiveCapture::NativeRegisters() const {
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, StoppedThread()));
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (!thread || !::GetThreadContext(thread.get(), &context))
        throw std::runtime_error("Could not read the stopped thread context.");
    return context;
}

std::vector<DWORD64> LiveCapture::NativeStack() const {
    auto context = NativeRegisters();
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, StoppedThread()));
    std::vector<DWORD64> frames{context.Rip};
    if (!::SymInitializeW(process_, nullptr, TRUE)) return frames;
    struct Symbols {
        HANDLE process;
        ~Symbols() { ::SymCleanup(process); }
    } symbols{process_};
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    for (int depth = 1; depth < 64 && ::StackWalk64(IMAGE_FILE_MACHINE_AMD64, process_, thread.get(),
            &frame, &context, nullptr, ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr); ++depth) {
        if (!frame.AddrPC.Offset) break;
        if (frames.back() != frame.AddrPC.Offset) frames.push_back(frame.AddrPC.Offset);
        else if (frames.size() > 1) break;
    }
    return frames;
}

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

DWORD LiveCapture::StoppedThread() const noexcept {
    return debug_stop_ ? debug_stop_->dwThreadId : 0;
}

bool LiveCapture::StopOwnedLaunch() noexcept {
    if (!owns_launch_ || !running_ || ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) return true;
    if (!::TerminateProcess(process_, ERROR_CANCELLED))
        return ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
    ContinueDebugStop();
    return true;
}

bool LiveCapture::Poll() {
    if (!running_) return false;
    constexpr std::size_t limit = 8 * 1024 * 1024;
    constexpr DWORD budget = 64 * 1024;
    DWORD remaining = budget;
    bool changed = false;
    while (remaining) {
        DWORD available = 0;
        if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr) || !available) break;
        char buffer[4096];
        DWORD copied = 0;
        const auto count = (std::min)({available, remaining, static_cast<DWORD>(sizeof(buffer))});
        if (!::ReadFile(pipe_, buffer, count, &copied, nullptr) || !copied) break;
        remaining -= copied;
        const auto accepted = (std::min)(static_cast<std::size_t>(copied), limit - output_.size());
        output_.append(buffer, accepted);
        changed |= accepted != 0 || (!truncated_ && accepted != copied);
        truncated_ |= accepted != copied;
    }
    if (remaining && ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
        DWORD pending = 0;
        if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &pending, nullptr) || !pending) {
            ::GetExitCodeProcess(process_, &exit_code_);
            running_ = false;
            changed = true;
        }
    }
    return changed;
}

} // namespace winand::devtools
