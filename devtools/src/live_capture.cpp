#include "live_capture.h"

#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cwchar>
#include <cstring>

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
        if (owns_launch_) StopOwnedLaunch();
        CancelStep();
        ReleaseRearmThreads();
        ::DebugActiveProcessStop(pid_);
    }
    CleanupSymbols();
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
}

void LiveCapture::Launch(const std::filesystem::path& path, bool native_debug, unsigned short java_port, const std::wstring& symbol_path) {
    if (running_) throw std::runtime_error("A launch is already running.");
    const auto executable = std::filesystem::absolute(path);
    CleanupSymbols();
    symbol_path_ = executable.parent_path().wstring();
    if (!symbol_path.empty()) symbol_path_ += L";" + symbol_path;
    for (const auto* key : {L"_NT_SYMBOL_PATH", L"_NT_ALT_SYMBOL_PATH"}) {
        const DWORD size = ::GetEnvironmentVariableW(key, nullptr, 0);
        if (!size) continue;
        std::wstring value(size, L'\0');
        const DWORD used = ::GetEnvironmentVariableW(key, value.data(), size);
        if (used && used < size) { value.resize(used); symbol_path_ += L";" + value; }
    }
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
    {
        struct Environment {
            wchar_t* entries = ::GetEnvironmentStringsW();
            ~Environment() { if (entries) ::FreeEnvironmentStringsW(entries); }
        } inherited_environment;
        if (!inherited_environment.entries) throw std::runtime_error("Could not read launch environment.");
        constexpr auto key = L"WINAND_ART_JDWP_CONNECT=";
        const auto setting = std::wstring(key) + L"127.0.0.1:" + std::to_wstring(java_port);
        bool inserted = false;
        const auto append = [&](const wchar_t* value) {
            environment.append(value);
            environment.push_back(L'\0');
        };
        for (auto entry = inherited_environment.entries; *entry; entry += std::wcslen(entry) + 1) {
            if (_wcsnicmp(entry, key, std::wcslen(key)) == 0 || _wcsnicmp(entry, L"WINAND_ART_JDWP_PORT=", std::wcslen(L"WINAND_ART_JDWP_PORT=")) == 0) continue;
            if (java_port && !inserted && _wcsicmp(entry, setting.c_str()) > 0) {
                append(setting.c_str());
                inserted = true;
            }
            append(entry);
        }
        if (java_port && !inserted) append(setting.c_str());
        if (environment.empty()) environment.push_back(L'\0');
        environment.push_back(L'\0');
    }
    const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW |
        CREATE_UNICODE_ENVIRONMENT |
        (native_debug ? DEBUG_ONLY_THIS_PROCESS : 0);
    if (!::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        flags, environment.data(),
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
    source_breakpoints_.clear();
    threads_.clear();
    ReleaseRearmThreads();
    exit_code_ = 0;
    running_ = true;
    truncated_ = false;
    output_.clear();
    native_debug_ = entry_pending_ = native_debug;
    debug_stop_.reset();
    stepping_thread_ = breakpoint_thread_ = 0;
    breakpoint_stop_ = step_stop_ = exception_stop_ = false;
    step_plan_.reset();
    rearm_address_ = step_return_ = 0;
    rearm_thread_ = step_return_thread_ = 0;
    if (native_debug) {
        ::SymSetOptions((::SymGetOptions() | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_UNDNAME) & ~SYMOPT_LOAD_ANYTHING);
        symbols_ = ::SymInitializeW(process_, symbol_path_.c_str(), FALSE) != FALSE;
    }
}

std::optional<DEBUG_EVENT> LiveCapture::PollDebugStop(bool watch_modules) {
    if (!native_debug_ || !running_ || debug_stop_) return std::nullopt;
    for (int index = 0; index < 32; ++index) {
        DEBUG_EVENT event{};
        if (!::WaitForDebugEvent(&event, 0)) break;
        DWORD disposition = DBG_CONTINUE;
        if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT) {
            threads_.insert(event.dwThreadId);
            LoadSymbols(event.u.CreateProcessInfo.hFile, reinterpret_cast<DWORD64>(event.u.CreateProcessInfo.lpBaseOfImage));
            if (event.u.CreateProcessInfo.hFile) ::CloseHandle(event.u.CreateProcessInfo.hFile);
        }
        if (event.dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT) threads_.insert(event.dwThreadId);
        if (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) threads_.erase(event.dwThreadId);
        if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT) {
            LoadSymbols(event.u.LoadDll.hFile, reinterpret_cast<DWORD64>(event.u.LoadDll.lpBaseOfDll));
            if (event.u.LoadDll.hFile) ::CloseHandle(event.u.LoadDll.hFile);
        }
        if (event.dwDebugEventCode == UNLOAD_DLL_DEBUG_EVENT) {
            const auto base = reinterpret_cast<DWORD64>(event.u.UnloadDll.lpBaseOfDll);
            if (symbols_) ::SymUnloadModule64(process_, base);
            for (auto it = source_breakpoints_.begin(); it != source_breakpoints_.end();) {
                if (it->second.module == base) it = source_breakpoints_.erase(it); else ++it;
            }
        }
        if (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) {
            if (step_return_thread_ == event.dwThreadId) { step_return_thread_ = 0; step_return_ = 0; }
            if (stepping_thread_ == event.dwThreadId) stepping_thread_ = 0;
            if (breakpoint_thread_ == event.dwThreadId) breakpoint_thread_ = 0;
            if (step_plan_ && step_plan_->thread == event.dwThreadId) CancelStep();
            if (rearm_thread_ == event.dwThreadId) RearmSourceBreakpoint();
        }
        if (watch_modules && !entry_pending_ && event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT) {
            debug_stop_ = event;
            return debug_stop_;
        }
        if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
            if (entry_pending_ && event.u.Exception.dwFirstChance && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                entry_pending_ = false;
                debug_stop_ = event;
                return debug_stop_;
            }
            const auto address = reinterpret_cast<DWORD64>(event.u.Exception.ExceptionRecord.ExceptionAddress);
            const auto software = source_breakpoints_.find(address);
            if (software != source_breakpoints_.end() && event.u.Exception.dwFirstChance && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                debug_stop_ = event;
                Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, event.dwThreadId));
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL;
                auto* target = reinterpret_cast<void*>(address);
                if (!thread || !::GetThreadContext(thread.get(), &context) || !HoldRearmThreads(event.dwThreadId) ||
                    !::WriteProcessMemory(process_, target, &software->second.byte, 1, nullptr)) {
                    ReleaseRearmThreads();
                    throw std::runtime_error("Could not restore native source breakpoint.");
                }
                ::FlushInstructionCache(process_, target, 1);
                rearm_address_ = address;
                rearm_thread_ = event.dwThreadId;
                context.Rip = address;
                if (!::SetThreadContext(thread.get(), &context)) throw std::runtime_error("Could not rewind native breakpoint.");
                breakpoint_stop_ = true;
                CancelStep();
                return debug_stop_;
            }
            if (event.u.Exception.dwFirstChance && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP) {
                Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, event.dwThreadId));
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL | CONTEXT_DEBUG_REGISTERS;
                if (thread && ::GetThreadContext(thread.get(), &context)) {
                    const bool user_break = event.dwThreadId == breakpoint_thread_ && (context.Dr6 & 1);
                    const bool temporary = event.dwThreadId == step_return_thread_ && (context.Dr6 & 2);
                    const bool tracing = event.dwThreadId == stepping_thread_;
                    const bool rearming = event.dwThreadId == rearm_thread_ && rearm_address_;
                    if (user_break || temporary || tracing || rearming) {
                        context.EFlags &= ~0x100UL;
                        context.Dr6 &= ~0x4003ULL;
                        if (!::SetThreadContext(thread.get(), &context)) throw std::runtime_error("Could not clear native trap state.");
                        stepping_thread_ = 0;
                        debug_stop_ = event;
                        if (rearming && !RearmSourceBreakpoint()) throw std::runtime_error("Could not rearm source breakpoint.");
                        if (user_break) {
                            breakpoint_stop_ = true;
                            CancelStep();
                            return debug_stop_;
                        }
                        if (temporary && !SetStepReturn(0)) throw std::runtime_error("Could not remove temporary breakpoint.");
                        if (step_plan_ && event.dwThreadId == step_plan_->thread) {
                            if (FinishStep()) { CancelStep(); step_stop_ = true; return debug_stop_; }
                            if (!ContinueDebugStop(!step_return_)) throw std::runtime_error("Could not continue native source step.");
                            continue;
                        }
                        if (tracing && !rearming) { step_stop_ = true; return debug_stop_; }
                        if (!ContinueDebugStop()) throw std::runtime_error("Could not continue breakpoint rearm.");
                        continue;
                    }
                }
            }
            if (rearm_address_ && rearm_thread_ == event.dwThreadId) {
                if (!RearmSourceBreakpoint()) throw std::runtime_error("Could not restore breakpoint after exception.");
            }
            disposition = DBG_EXCEPTION_NOT_HANDLED;
            if (!event.u.Exception.dwFirstChance && break_on_exception_) {
                debug_stop_ = event;
                CancelStep();
                exception_stop_ = true;
                return debug_stop_;
            }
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
    const bool trace = !exception_stop_ && (single_step || (rearm_address_ && rearm_thread_ == thread_id));
    if (trace || breakpoint_stop_) {
        thread.reset(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, thread_id));
        original.ContextFlags = CONTEXT_CONTROL;
        if (!thread || !::GetThreadContext(thread.get(), &original)) return false;
        auto context = original;
        if (trace) context.EFlags |= 0x100;
        if (breakpoint_stop_) context.EFlags |= 0x10000;
        if (!::SetThreadContext(thread.get(), &context)) return false;
    }
    if (!::ContinueDebugEvent(debug_stop_->dwProcessId, thread_id, exception_stop_ ? DBG_EXCEPTION_NOT_HANDLED : DBG_CONTINUE)) {
        if (thread) ::SetThreadContext(thread.get(), &original);
        return false;
    }
    if (trace) stepping_thread_ = thread_id;
    else if (debug_stop_->dwDebugEventCode == EXCEPTION_DEBUG_EVENT && stepping_thread_ == thread_id) stepping_thread_ = 0;
    breakpoint_stop_ = step_stop_ = exception_stop_ = false;
    debug_stop_.reset();
    return true;
}

void LiveCapture::CleanupSymbols() noexcept {
    if (symbols_) ::SymCleanup(process_);
    symbols_ = false;
}

void LiveCapture::LoadSymbols(HANDLE file, DWORD64 base) {
    if (!symbols_) return;
    wchar_t path[32768]{};
    const DWORD length = file && file != INVALID_HANDLE_VALUE ? ::GetFinalPathNameByHandleW(file, path, static_cast<DWORD>(std::size(path)), FILE_NAME_NORMALIZED) : 0;
    std::wstring image = length && length < std::size(path) ? std::wstring(path, length) : L"";
    if (image.starts_with(L"\\\\?\\UNC\\")) image = L"\\\\" + image.substr(8);
    else if (image.starts_with(L"\\\\?\\")) image.erase(0, 4);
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

void LiveCapture::ReleaseRearmThreads() noexcept {
    for (auto thread : rearm_suspended_) { ::ResumeThread(thread); ::CloseHandle(thread); }
    rearm_suspended_.clear();
}

bool LiveCapture::HoldRearmThreads(DWORD owner) {
    ReleaseRearmThreads();
    rearm_suspended_.reserve(threads_.size());
    for (const auto id : threads_) {
        if (id == owner) continue;
        Handle thread(::OpenThread(THREAD_SUSPEND_RESUME, FALSE, id));
        if (!thread || ::SuspendThread(thread.get()) == MAXDWORD) { ReleaseRearmThreads(); return false; }
        rearm_suspended_.push_back(thread.release());
    }
    return true;
}

bool LiveCapture::RearmSourceBreakpoint() noexcept {
    if (!rearm_address_) return true;
    const unsigned char trap = 0xcc;
    auto* target = reinterpret_cast<void*>(rearm_address_);
    const bool exists = source_breakpoints_.count(rearm_address_) != 0;
    const bool success = !exists || ::WriteProcessMemory(process_, target, &trap, 1, nullptr);
    if (success && exists) ::FlushInstructionCache(process_, target, 1);
    if (success) { rearm_address_ = 0; rearm_thread_ = 0; }
    ReleaseRearmThreads();
    return success;
}

bool LiveCapture::SetStepReturn(DWORD64 address) noexcept {
    const DWORD id = step_return_thread_ ? step_return_thread_ : StoppedThread();
    if (!id) return !address;
    if (!address && !step_return_thread_) return true;
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, id));
    CONTEXT context{};
    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!thread || !::GetThreadContext(thread.get(), &context)) return false;
    if (!step_return_thread_ && (context.Dr7 & 12)) return false;
    context.Dr1 = address;
    context.Dr6 &= ~2ULL;
    context.Dr7 &= ~0xf0000cULL;
    if (address) context.Dr7 |= 4;
    if (!::SetThreadContext(thread.get(), &context)) return false;
    step_return_ = address;
    step_return_thread_ = address ? id : 0;
    return true;
}

void LiveCapture::CancelStep() noexcept {
    if (step_return_thread_) {
        if (!SetStepReturn(0) && !threads_.count(step_return_thread_)) { step_return_thread_ = 0; step_return_ = 0; }
    }
    if (stepping_thread_ && debug_stop_) {
        Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, stepping_thread_));
        CONTEXT context{}; context.ContextFlags = CONTEXT_CONTROL;
        if (thread && ::GetThreadContext(thread.get(), &context)) { context.EFlags &= ~0x100UL; ::SetThreadContext(thread.get(), &context); }
        stepping_thread_ = 0;
    }
    step_plan_.reset();
}

bool LiveCapture::Step(NativeStep mode, bool instruction) {
    if (exception_stop_) return false;
    if (!StoppedThread()) return false;
    CancelStep();
    const auto registers = NativeRegisters();
    auto stack = NativeStack();
    if (mode == NativeStep::Out && stack.size() < 2) return false;
    step_plan_ = StepPlan{mode, StoppedThread(), instruction, NativeSource(registers.Rip), std::move(stack), registers.Rsp};
    if (mode == NativeStep::Out) SetStepReturn(step_plan_->stack[1]);
    if (mode == NativeStep::Over && instruction) {
        try {
            const auto instructions = Disassemble(registers.Rip, 2);
            if (instructions.size() == 2) {
                const auto& text = instructions.front().text;
                const auto start = text.find_first_not_of(" \t");
                if (start != text.npos && std::string_view(text).substr(start).starts_with("call")) SetStepReturn(instructions[1].address);
            }
        } catch (const std::exception&) {}
    }
    if (ContinueDebugStop(!step_return_)) return true;
    CancelStep();
    return false;
}

bool LiveCapture::FinishStep() {
    auto& plan = *step_plan_;
    const auto registers = NativeRegisters();
    const auto stack = NativeStack();
    const auto source = NativeSource(registers.Rip);
    const bool deeper = stack.size() > plan.stack.size() || (stack.size() == 1 && plan.stack.size() == 1 && registers.Rsp < plan.rsp);
    const bool returned = stack.size() < plan.stack.size() ||
        (plan.stack.size() > 1 && registers.Rip == plan.stack[1] && registers.Rsp > plan.rsp);
    if (!--plan.budget) return true;
    if (plan.mode == NativeStep::Out) {
        if (returned && (plan.instruction || source)) return true;
        if (!returned && !step_return_ && plan.stack.size() > 1) SetStepReturn(plan.stack[1]);
        return false;
    }
    if (plan.mode == NativeStep::Over && deeper) {
        if (stack.size() > 1) SetStepReturn(stack[1]);
        return false;
    }
    if (plan.instruction) return true;
    if (source && (!plan.source || source != plan.source || deeper || returned)) return true;
    return false;
}

std::optional<DWORD64> LiveCapture::ResolveSourceLine(const std::wstring& path, DWORD line) const {
    if (!StoppedThread()) return std::nullopt;
    IMAGEHLP_LINEW64 location{};
    location.SizeOfStruct = sizeof(location);
    LONG displacement = 0;
    const bool found = symbols_ && ::SymGetLineFromNameW64(
        process_, nullptr, path.c_str(), line, &displacement, &location) && location.LineNumber == line;
    if (!found || !location.Address) return std::nullopt;
    return location.Address;
}

bool LiveCapture::RestoreSourceBreakpoint() noexcept {
    bool success = true;
    for (const auto& [address, point] : source_breakpoints_) {
        if (address == rearm_address_) continue;
        auto* target = reinterpret_cast<void*>(address);
        if (!::WriteProcessMemory(process_, target, &point.byte, 1, nullptr)) success = false;
        else ::FlushInstructionCache(process_, target, 1);
    }
    source_breakpoints_.clear();
    rearm_address_ = 0;
    rearm_thread_ = 0;
    ReleaseRearmThreads();
    return success;
}

bool LiveCapture::SetSourceBreakpoint(DWORD64 address, bool enabled) {
    if (!StoppedThread() || !address) return false;
    auto found = source_breakpoints_.find(address);
    auto* target = reinterpret_cast<void*>(address);
    if (!enabled) {
        if (found == source_breakpoints_.end()) return true;
        if (address != rearm_address_) {
            if (!::WriteProcessMemory(process_, target, &found->second.byte, 1, nullptr)) return false;
            ::FlushInstructionCache(process_, target, 1);
        } else {
            rearm_address_ = 0; rearm_thread_ = 0; ReleaseRearmThreads();
        }
        source_breakpoints_.erase(found);
        return true;
    }
    if (found != source_breakpoints_.end()) return true;
    unsigned char byte = 0;
    const unsigned char trap = 0xcc;
    MEMORY_BASIC_INFORMATION info{};
    if (!::VirtualQueryEx(process_, target, &info, sizeof(info)) || !::ReadProcessMemory(process_, target, &byte, 1, nullptr) || byte == trap) return false;
    const auto inserted = source_breakpoints_.emplace(address, SoftwareBreakpoint{byte, reinterpret_cast<DWORD64>(info.AllocationBase)});
    if (!::WriteProcessMemory(process_, target, &trap, 1, nullptr)) { source_breakpoints_.erase(inserted.first); return false; }
    ::FlushInstructionCache(process_, target, 1);
    return true;
}

bool LiveCapture::SetInstructionBreakpoint(DWORD64 address, bool source) noexcept {
    if (!StoppedThread()) return false;
    if (source) { try { return SetSourceBreakpoint(address, true); } catch (...) { return false; } }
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

CONTEXT LiveCapture::NativeRegisters(DWORD id) const {
    if (!StoppedThread() || (id && !threads_.count(id))) throw std::runtime_error("Native thread is not stopped.");
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id ? id : StoppedThread()));
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (!thread || !::GetThreadContext(thread.get(), &context))
        throw std::runtime_error("Could not read the stopped thread context.");
    return context;
}

std::optional<std::pair<std::wstring, DWORD>> LiveCapture::NativeSource(DWORD64 address) const {
    IMAGEHLP_LINEW64 location{};
    location.SizeOfStruct = sizeof(location);
    DWORD displacement = 0;
    std::optional<std::pair<std::wstring, DWORD>> result;
    if (symbols_ && ::SymGetLineFromAddrW64(process_, address, &displacement, &location) &&
        location.FileName && location.LineNumber)
        result.emplace(location.FileName, location.LineNumber);
    return result;
}

std::optional<EXCEPTION_DEBUG_INFO> LiveCapture::ExceptionInfo() const {
    if (!exception_stop_ || !debug_stop_) return {};
    return debug_stop_->u.Exception;
}

namespace {
struct LocalReadContext { HANDLE process; CONTEXT context; DWORD64 frame, stack; bool top; std::vector<NativeLocal> values; };
std::optional<DWORD64> ReadCvRegister(const CONTEXT& c, ULONG reg) {
    switch (reg) {
    case 328: return c.Rax; case 329: return c.Rbx; case 330: return c.Rcx; case 331: return c.Rdx;
    case 332: return c.Rsi; case 333: return c.Rdi; case 334: return c.Rbp; case 335: return c.Rsp;
    case 336: return c.R8; case 337: return c.R9; case 338: return c.R10; case 339: return c.R11;
    case 340: return c.R12; case 341: return c.R13; case 342: return c.R14; case 343: return c.R15;
    case 33: return c.Rip; case 17: return DWORD(c.Rax); case 18: return DWORD(c.Rcx); case 19: return DWORD(c.Rdx);
    case 20: return DWORD(c.Rbx); case 21: return DWORD(c.Rsp); case 22: return DWORD(c.Rbp); case 23: return DWORD(c.Rsi); case 24: return DWORD(c.Rdi);
    default: return {};
    }
}
BOOL CALLBACK EnumNativeLocal(PSYMBOL_INFOW sym, ULONG, PVOID context) {
    auto& c = *static_cast<LocalReadContext*>(context);
    if (!(sym->Flags & (SYMFLAG_LOCAL | SYMFLAG_PARAMETER)) || c.values.size() >= 1024) return TRUE;
    NativeLocal local{std::wstring(sym->Name, sym->NameLen), L"<unavailable>"};
    DWORD64 length = sym->Size;
    if (!length && sym->TypeIndex) ::SymGetTypeInfo(c.process, sym->ModBase, sym->TypeIndex, TI_GET_LENGTH, &length);
    DWORD64 value = 0, address = 0; bool read = false;
    if (length && length <= 8) {
        if (sym->Flags & SYMFLAG_REGISTER) {
            if (c.top) { if (auto r = ReadCvRegister(c.context, sym->Register)) { value = *r; read = true; } }
        } else if (sym->Flags & SYMFLAG_VALUEPRESENT) { value = sym->Value; read = true; }
        else {
            if (sym->Flags & SYMFLAG_REGREL) {
                if (c.top) { if (auto r = ReadCvRegister(c.context, sym->Register)) address = *r + sym->Address; }
                else if (sym->Register == 335 || sym->Register == 21) address = c.stack + sym->Address;
            } else if (sym->Flags & SYMFLAG_FRAMEREL) address = c.frame + sym->Address;
            else if (!(sym->Flags & (SYMFLAG_TLSREL | SYMFLAG_ILREL))) address = sym->Address;
            SIZE_T got = 0; if (address) read = ::ReadProcessMemory(c.process, reinterpret_cast<void*>(address), &value, static_cast<SIZE_T>(length), &got) && got == length;
        }
        if (read) {
            if (length < 8) value &= (1ULL << (length*8))-1;
            DWORD basic = 0, tag = 0;
            ::SymGetTypeInfo(c.process, sym->ModBase, sym->TypeIndex, TI_GET_SYMTAG, &tag);
            ::SymGetTypeInfo(c.process, sym->ModBase, sym->TypeIndex, TI_GET_BASETYPE, &basic);
            if (tag == 16 && (basic == 6 || basic == 13)) {
                if (length < 8 && (value & (1ULL << (length*8-1)))) value |= ~((1ULL << (length*8))-1);
                local.value = std::to_wstring(static_cast<long long>(value));
            } else if (tag == 16 && (basic == 7 || basic == 14 || basic == 2 || basic == 3)) local.value = std::to_wstring(value);
            else if (tag == 16 && basic == 10) local.value = value ? L"true" : L"false";
            else if (tag == 16 && basic == 8 && length == 4) { float f; auto bits = static_cast<DWORD>(value); std::memcpy(&f, &bits, 4); local.value = std::to_wstring(f); }
            else if (tag == 16 && basic == 8 && length == 8) { double f; std::memcpy(&f, &value, 8); local.value = std::to_wstring(f); }
            else { wchar_t hex[20]{}; swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(value)); local.value = hex; }
        }
    }
    c.values.push_back(std::move(local)); return TRUE;
}
}
std::vector<NativeLocal> LiveCapture::NativeLocals(DWORD id, unsigned depth) const {
    if (!symbols_ || depth >= 64) return {};
    auto context = NativeRegisters(id);
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id ? id : StoppedThread()));
    STACKFRAME64 frame{}; frame.AddrPC = {context.Rip, 0, AddrModeFlat}; frame.AddrStack = {context.Rsp, 0, AddrModeFlat}; frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    for (unsigned i = 0; i < depth; ++i) {
        const auto old = frame.AddrPC.Offset; const auto old_stack = frame.AddrStack.Offset;
        unsigned attempts = 0;
        do { if (++attempts > 3 || !::StackWalk64(IMAGE_FILE_MACHINE_AMD64, process_, thread.get(), &frame, &context, nullptr, ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr) || !frame.AddrPC.Offset) return {}; } while (frame.AddrPC.Offset == old && frame.AddrStack.Offset == old_stack);
    }
    IMAGEHLP_STACK_FRAME scope{}; scope.InstructionOffset = frame.AddrPC.Offset - (depth ? 1 : 0); scope.FrameOffset = frame.AddrFrame.Offset; scope.StackOffset = frame.AddrStack.Offset;
    ::SetLastError(ERROR_SUCCESS);
    if (!::SymSetContext(process_, &scope, nullptr) && ::GetLastError() != ERROR_SUCCESS) return {};
    LocalReadContext state{process_, context, scope.FrameOffset, scope.StackOffset, depth == 0, {}};
    ::SymEnumSymbolsW(process_, 0, nullptr, EnumNativeLocal, &state);
    return state.values;
}

std::wstring LiveCapture::NativeFunction(DWORD64 address) const {
    if (!symbols_) return {};
    alignas(SYMBOL_INFOW) unsigned char storage[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
    symbol->MaxNameLen = 1024;
    DWORD64 displacement = 0;
    if (!::SymFromAddrW(process_, address, &displacement, symbol)) return {};
    return std::wstring(symbol->Name, symbol->NameLen);
}

std::vector<DWORD64> LiveCapture::NativeStack(DWORD id) const {
    auto context = NativeRegisters(id);
    Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id ? id : StoppedThread()));
    std::vector<DWORD64> frames{context.Rip};
    if (!symbols_) return frames;
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    DWORD64 previous_pc = frame.AddrPC.Offset, previous_sp = frame.AddrStack.Offset;
    unsigned repeats = 0;
    for (unsigned attempt = 0; attempt < 128 && frames.size() < 64 && ::StackWalk64(IMAGE_FILE_MACHINE_AMD64, process_, thread.get(),
            &frame, &context, nullptr, ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr); ++attempt) {
        if (!frame.AddrPC.Offset) break;
        if (previous_pc == frame.AddrPC.Offset && previous_sp == frame.AddrStack.Offset) { if (++repeats >= 2) break; continue; }
        repeats = 0; previous_pc = frame.AddrPC.Offset; previous_sp = frame.AddrStack.Offset;
        frames.push_back(previous_pc);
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
            threads_.clear();
            ReleaseRearmThreads();
            CleanupSymbols();
            changed = true;
        }
    }
    return changed;
}

} // namespace winand::devtools
