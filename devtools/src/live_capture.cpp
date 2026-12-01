#include "live_capture.h"

#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cwchar>
#include <cstring>
#include <chrono>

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
        if (owns_launch_) EndForRestart();
        else Detach();
        CancelStep();
        ReleaseRearmThreads();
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
        wchar_t inspect_setting[2]{};
        const auto disable_inspection = ::GetEnvironmentVariableW(L"WINAND_DEVTOOLS_INSPECT", inspect_setting, 2) == 1 && inspect_setting[0] == L'0';
        const std::wstring inspect = disable_inspection ? L"WINAND_DEVTOOLS_INSPECT=0" : L"WINAND_DEVTOOLS_INSPECT=1";
        std::vector<std::wstring> settings{inspect};
        if (java_port) settings.insert(settings.begin(), setting);
        size_t inserted = 0;
        const auto append = [&](const wchar_t* value) {
            environment.append(value);
            environment.push_back(L'\0');
        };
        for (auto entry = inherited_environment.entries; *entry; entry += std::wcslen(entry) + 1) {
            if (_wcsnicmp(entry, key, std::wcslen(key)) == 0 || _wcsnicmp(entry, L"WINAND_ART_JDWP_PORT=", std::wcslen(L"WINAND_ART_JDWP_PORT=")) == 0 ||
                _wcsnicmp(entry, L"WINAND_DEVTOOLS_INSPECT=", std::wcslen(L"WINAND_DEVTOOLS_INSPECT=")) == 0) continue;
            while (inserted < settings.size() && _wcsicmp(entry, settings[inserted].c_str()) > 0) append(settings[inserted++].c_str());
            append(entry);
        }
        while (inserted < settings.size()) append(settings[inserted++].c_str());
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
    modules_.clear(); guest_modules_.clear();
    pause_pending_ = pause_stop_ = false; pause_target_ = pause_helper_ = 0; pause_existing_.clear();
    ReleaseRearmThreads();
    exit_code_ = 0;
    running_ = true;
    truncated_ = false;
    output_.clear();
    native_debug_ = entry_pending_ = native_debug;
    debug_stop_.reset();
    stepping_thread_ = breakpoint_thread_ = 0;
    breakpoint_stop_ = step_stop_ = exception_stop_ = false;
    data_thread_ = data_count_ = 0; data_stop_ = false;
    step_plan_.reset();
    rearm_address_ = step_return_ = 0;
    rearm_thread_ = step_return_thread_ = 0;
    if (native_debug) {
        ::SymSetOptions((::SymGetOptions() | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_UNDNAME) & ~SYMOPT_LOAD_ANYTHING);
        symbols_ = ::SymInitializeW(process_, symbol_path_.c_str(), FALSE) != FALSE;
    }
}

void LiveCapture::Attach(DWORD pid, const std::wstring& symbol_path) {
    if (running_ || !pid || pid == ::GetCurrentProcessId()) throw std::runtime_error("Invalid native attach target.");
    Handle target(::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_SUSPEND_RESUME | PROCESS_CREATE_THREAD | SYNCHRONIZE, FALSE, pid));
    if (!target) throw std::runtime_error("Could not open target process for debugging.");
    BOOL wow64 = FALSE;
    if (!::IsWow64Process(target.get(), &wow64) || wow64) throw std::runtime_error("Only native x64 Windows processes are supported.");
    if (!::DebugActiveProcess(pid)) throw std::runtime_error("DebugActiveProcess failed: " + std::to_string(::GetLastError()));
    ::DebugSetProcessKillOnExit(FALSE);
    CleanupSymbols();
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
    pipe_ = nullptr; process_ = target.release(); pid_ = pid; owns_launch_ = false;
    running_ = native_debug_ = entry_pending_ = true;
    truncated_ = false; exit_code_ = 0; output_.clear();
    threads_.clear(); modules_.clear(); guest_modules_.clear(); source_breakpoints_.clear();
    pause_pending_ = pause_stop_ = false; pause_target_ = pause_helper_ = 0; pause_existing_.clear();
    ReleaseRearmThreads(); debug_stop_.reset(); step_plan_.reset();
    stepping_thread_ = breakpoint_thread_ = data_thread_ = data_count_ = rearm_thread_ = step_return_thread_ = 0;
    rearm_address_ = step_return_ = 0; breakpoint_stop_ = step_stop_ = exception_stop_ = data_stop_ = false;
    symbol_path_ = symbol_path;
    ::SymSetOptions((::SymGetOptions() | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_UNDNAME) & ~SYMOPT_LOAD_ANYTHING);
    symbols_ = ::SymInitializeW(process_, symbol_path_.empty() ? nullptr : symbol_path_.c_str(), FALSE) != FALSE;
}

bool LiveCapture::Detach() noexcept {
    if (!running_ || !native_debug_) return true;
    if (owns_launch_) return false;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!debug_stop_ && std::chrono::steady_clock::now() < deadline) {
            if (!pause_pending_ && !entry_pending_ && !threads_.empty()) Pause();
            PollDebugStop();
            if (!debug_stop_) ::Sleep(1);
        }
        if (!debug_stop_) return false;
        // Restore only our own breakpoints before releasing an external process.
        if (!RestoreSourceBreakpoint()) return false;
        CancelStep();
        if (!SetInstructionBreakpoint(0) || !SetDataBreakpoints(0, {})) return false;
        if (!ContinueDebugStop()) return false;
        if (!::DebugActiveProcessStop(pid_)) return false;
        running_ = native_debug_ = false;
        threads_.clear(); modules_.clear(); guest_modules_.clear(); CleanupSymbols();
        return true;
    } catch (...) { return false; }
}

bool LiveCapture::EndForRestart() noexcept {
    if (!owns_launch_) return false;
    if (!running_) return true;
    if (!StopOwnedLaunch()) return false;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (running_ && std::chrono::steady_clock::now() < deadline) {
            if (native_debug_) { PollDebugStop(); if (debug_stop_ && !ContinueDebugStop()) return false; }
            Poll();
            if (running_) ::Sleep(1);
        }
        return !running_;
    } catch (...) { return false; }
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
        if (event.dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT) {
            threads_.insert(event.dwThreadId);
            if (pause_pending_ && reinterpret_cast<DWORD64>(event.u.CreateThread.lpStartAddress) == pause_entry_)
                pause_helper_ = event.dwThreadId;
        }
        if (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) threads_.erase(event.dwThreadId);
        if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT) {
            LoadSymbols(event.u.LoadDll.hFile, reinterpret_cast<DWORD64>(event.u.LoadDll.lpBaseOfDll));
            if (event.u.LoadDll.hFile) ::CloseHandle(event.u.LoadDll.hFile);
        }
        if (event.dwDebugEventCode == UNLOAD_DLL_DEBUG_EVENT) {
            const auto base = reinterpret_cast<DWORD64>(event.u.UnloadDll.lpBaseOfDll);
            modules_.erase(base);
            pdb_locations_.erase(base);
            if (symbols_) ::SymUnloadModule64(process_, base);
            for (auto it = source_breakpoints_.begin(); it != source_breakpoints_.end();) {
                if (it->second.module == base) it = source_breakpoints_.erase(it); else ++it;
            }
        }
        if (event.dwDebugEventCode == EXIT_THREAD_DEBUG_EVENT) {
            if (step_return_thread_ == event.dwThreadId) { step_return_thread_ = 0; step_return_ = 0; }
            if (stepping_thread_ == event.dwThreadId) stepping_thread_ = 0;
            if (breakpoint_thread_ == event.dwThreadId) breakpoint_thread_ = 0;
            if (data_thread_ == event.dwThreadId) { data_thread_ = data_count_ = 0; }
            if (step_plan_ && step_plan_->thread == event.dwThreadId) CancelStep();
            if (rearm_thread_ == event.dwThreadId) RearmSourceBreakpoint();
        }
        const bool guest_module_event = event.dwDebugEventCode == OUTPUT_DEBUG_STRING_EVENT && HandleGuestMapping(event);
        if (watch_modules && !entry_pending_ && (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT || guest_module_event)) {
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
            if (pause_pending_ && event.u.Exception.dwFirstChance &&
                event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT &&
                (event.dwThreadId == pause_helper_ || (address == pause_break_ && !pause_existing_.count(event.dwThreadId)))) {
                pause_pending_ = false;
                pause_existing_.clear();
                pause_helper_ = event.dwThreadId;
                if (!threads_.count(pause_target_) || pause_target_ == pause_helper_) {
                    pause_target_ = 0;
                    for (auto id : threads_) if (id != pause_helper_) { pause_target_ = id; break; }
                }
                if (!pause_target_) pause_target_ = pause_helper_;
                debug_stop_ = event;
                CancelStep();
                pause_stop_ = true;
                return debug_stop_;
            }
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
                // The DAP condition/logpoint policy decides whether to discard the step.
                return debug_stop_;
            }
            if (event.u.Exception.dwFirstChance && event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_SINGLE_STEP) {
                Handle thread(::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, event.dwThreadId));
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL | CONTEXT_DEBUG_REGISTERS;
                if (thread && ::GetThreadContext(thread.get(), &context)) {
                    const bool user_break = event.dwThreadId == breakpoint_thread_ && (context.Dr6 & 1);
                    const auto data_mask = event.dwThreadId == data_thread_ ? (data_count_ == 2 ? 12ULL : data_count_ == 1 ? 4ULL : 0ULL) : 0ULL;
                    const bool data_break = event.dwThreadId == data_thread_ && (context.Dr6 & data_mask);
                    const bool temporary = event.dwThreadId == step_return_thread_ && (context.Dr6 & 2);
                    const bool tracing = event.dwThreadId == stepping_thread_;
                    const bool rearming = event.dwThreadId == rearm_thread_ && rearm_address_;
                    if (user_break || data_break || temporary || tracing || rearming) {
                        context.EFlags &= ~0x100UL;
                        context.Dr6 &= ~(0x4003ULL | data_mask);
                        if (!::SetThreadContext(thread.get(), &context)) throw std::runtime_error("Could not clear native trap state.");
                        stepping_thread_ = 0;
                        debug_stop_ = event;
                        if (rearming && !RearmSourceBreakpoint()) throw std::runtime_error("Could not rearm source breakpoint.");
                        if (user_break || data_break) {
                            breakpoint_stop_ = true; data_stop_ = data_break;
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
        if (!::ContinueDebugEvent(event.dwProcessId, event.dwThreadId, disposition))
            throw std::runtime_error("ContinueDebugEvent failed: " + std::to_string(::GetLastError()));
        if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) {
            native_debug_ = false;
            threads_.clear();
            break;
        }
    }
    return std::nullopt;
}

bool LiveCapture::ContinueDebugStop(bool single_step) noexcept {
    if (!debug_stop_) return false;
    const DWORD thread_id = StoppedThread();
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
    if (!::ContinueDebugEvent(debug_stop_->dwProcessId, debug_stop_->dwThreadId, exception_stop_ ? DBG_EXCEPTION_NOT_HANDLED : DBG_CONTINUE)) {
        if (thread) ::SetThreadContext(thread.get(), &original);
        return false;
    }
    if (trace) stepping_thread_ = thread_id;
    else if (debug_stop_->dwDebugEventCode == EXCEPTION_DEBUG_EVENT && stepping_thread_ == thread_id) stepping_thread_ = 0;
    breakpoint_stop_ = step_stop_ = exception_stop_ = pause_stop_ = data_stop_ = false;
    pause_target_ = pause_pending_ ? pause_target_ : 0;
    debug_stop_.reset();
    return true;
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
    const auto frames = NativeFrames();
    if (mode == NativeStep::Out && frames.size() < 2) return false;
    std::vector<DWORD64> stack;
    for (const auto& frame : frames) stack.push_back(frame.pc);
    step_plan_ = StepPlan{mode, StoppedThread(), instruction, NativeSource(registers.Rip), std::move(stack), registers.Rsp,
        frames.size() > 1 ? frames[1].stack : 0};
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
    const auto frames = NativeFrames();
    const auto source = NativeSource(registers.Rip);
    // A frame's caller return address AND caller SP identify the activation.
    // Stack depth alone changes when an unwind is partial or recursion occurs.
    size_t activation = SIZE_MAX;
    if (plan.caller_sp && plan.stack.size() > 1) {
        for (size_t i = 0; i + 1 < frames.size(); ++i) {
            if (frames[i+1].pc == plan.stack[1] && frames[i+1].stack == plan.caller_sp) {
                activation = i; break;
            }
        }
    }
    const bool deeper = activation != SIZE_MAX ? activation > 0 : registers.Rsp < plan.rsp;
    const bool returned = activation == SIZE_MAX &&
        (plan.caller_sp ? registers.Rsp >= plan.caller_sp : registers.Rsp > plan.rsp && frames.size() < plan.stack.size());
    if (!--plan.budget) return true;
    if (plan.mode == NativeStep::Out) {
        if (returned && (plan.instruction || source)) return true;
        if (!returned && !step_return_ && plan.stack.size() > 1) SetStepReturn(plan.stack[1]);
        return false;
    }
    if (plan.mode == NativeStep::Over && deeper) {
        // When the original activation is still present, return directly to it.
        // Otherwise single-step rather than placing a trap in an unrelated frame.
        if (activation != SIZE_MAX && activation < frames.size()) SetStepReturn(frames[activation].pc);
        return false;
    }
    if (plan.instruction) return true;
    if (source && (!plan.source || source != plan.source || deeper || returned)) return true;
    return false;
}

bool LiveCapture::RestoreSourceBreakpoint() noexcept {
    bool success = true;
    for (auto it = source_breakpoints_.begin(); it != source_breakpoints_.end();) {
        const auto address = it->first;
        auto* target = reinterpret_cast<void*>(address);
        if (address != rearm_address_ && !::WriteProcessMemory(process_, target, &it->second.byte, 1, nullptr)) {
            success = false; ++it; continue;
        }
        if (address != rearm_address_) ::FlushInstructionCache(process_, target, 1);
        it = source_breakpoints_.erase(it);
    }
    if (success) { rearm_address_ = 0; rearm_thread_ = 0; ReleaseRearmThreads(); }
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

std::optional<EXCEPTION_DEBUG_INFO> LiveCapture::ExceptionInfo() const {
    if (!exception_stop_ || !debug_stop_) return {};
    return debug_stop_->u.Exception;
}

DWORD LiveCapture::StoppedThread() const noexcept {
    return debug_stop_ ? (pause_stop_ ? pause_target_ : debug_stop_->dwThreadId) : 0;
}

bool LiveCapture::StopOwnedLaunch() noexcept {
    if (!owns_launch_ || !running_) return true;
    if (::WaitForSingleObject(process_, 0) != WAIT_OBJECT_0 &&
        !::TerminateProcess(process_, ERROR_CANCELLED) &&
        ::WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) return false;
    // The process is terminating: do not try to set trace/resume flags on
    // a dying thread, which can fail and strand the exit debug event.
    if (debug_stop_) {
        if (!::ContinueDebugEvent(debug_stop_->dwProcessId, debug_stop_->dwThreadId, DBG_CONTINUE)) return false;
        debug_stop_.reset();
    }
    ReleaseRearmThreads();
    stepping_thread_ = breakpoint_thread_ = data_thread_ = data_count_ = 0;
    rearm_thread_ = step_return_thread_ = 0; rearm_address_ = step_return_ = 0;
    step_plan_.reset(); breakpoint_stop_ = step_stop_ = exception_stop_ = pause_stop_ = data_stop_ = false;
    return true;
}

bool LiveCapture::Poll() {
    if (!running_) return false;
    constexpr std::size_t limit = 8 * 1024 * 1024;
    constexpr DWORD budget = 64 * 1024;
    DWORD remaining = budget;
    bool changed = false;
    while (pipe_ && remaining) {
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
    // Windows debug sessions must acknowledge EXIT_PROCESS before freeing
    // DbgHelp state or returning a DAP terminated event.
    if (remaining && !native_debug_ && ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
        DWORD pending = 0;
        if (!pipe_ || !::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &pending, nullptr) || !pending) {
            ::GetExitCodeProcess(process_, &exit_code_);
            running_ = false;
            threads_.clear(); modules_.clear(); guest_modules_.clear();
            pause_pending_ = pause_stop_ = false; pause_existing_.clear();
            ReleaseRearmThreads();
            CleanupSymbols();
            changed = true;
        }
    }
    return changed;
}

} // namespace winand::devtools
