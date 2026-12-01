#pragma once

#include <windows.h>
#include <filesystem>
#include <optional>
#include <vector>
#include <string>
#include <map>
#include <set>

namespace winand::devtools {

enum class NativeStep { Into, Over, Out };

struct NativeLocal { std::wstring name, value; };
struct NativeInstruction {
    DWORD64 address;
    std::string text;
};

class LiveCapture {
public:
    LiveCapture() = default;
    LiveCapture(const LiveCapture&) = delete;
    LiveCapture& operator=(const LiveCapture&) = delete;
    ~LiveCapture();

    void Launch(const std::filesystem::path& path, bool native_debug = false, unsigned short java_port = 0, const std::wstring& symbol_path = {});
    std::optional<DEBUG_EVENT> PollDebugStop(bool watch_modules = false);
    bool ContinueDebugStop(bool single_step = false) noexcept;
    bool Step(NativeStep mode, bool instruction = false);
    const std::set<DWORD>& NativeThreads() const noexcept { return threads_; }
    bool SetSourceBreakpoint(DWORD64 address, bool enabled);
    bool HasSourceBreakpoint(DWORD64 address) const noexcept { return source_breakpoints_.count(address) != 0; }
    void BreakOnUnhandledException(bool enable) noexcept { break_on_exception_ = enable; }
    bool IsExceptionStop() const noexcept { return exception_stop_; }
    std::optional<EXCEPTION_DEBUG_INFO> ExceptionInfo() const;
    std::vector<NativeLocal> NativeLocals(DWORD thread, unsigned frame) const;
    bool IsStepStop() const noexcept { return step_stop_; }
    std::vector<DWORD64> NativeStack(DWORD thread = 0) const;
    std::wstring NativeFunction(DWORD64 address) const;
    std::optional<std::pair<std::wstring, DWORD>> NativeSource(DWORD64 address) const;
    CONTEXT NativeRegisters(DWORD thread = 0) const;
    std::vector<NativeInstruction> Disassemble(DWORD64 address, unsigned count) const;
    std::optional<DWORD64> ResolveSourceLine(const std::wstring& path, DWORD line) const;
    bool SetInstructionBreakpoint(DWORD64 address, bool source = false) noexcept;
    bool IsBreakpointStop() const noexcept { return breakpoint_stop_; }
    DWORD StoppedThread() const noexcept;
    bool StopOwnedLaunch() noexcept;
    bool Poll();
    bool Running() const noexcept { return running_; }
    bool Truncated() const noexcept { return truncated_; }
    DWORD Pid() const noexcept { return pid_; }
    DWORD ExitCode() const noexcept { return exit_code_; }
    const std::string& Output() const noexcept { return output_; }

private:
    HANDLE process_ = nullptr;
    // Set only after this adapter successfully creates the process.
    bool owns_launch_ = false;
    HANDLE pipe_ = nullptr;
    DWORD pid_ = 0;
    DWORD exit_code_ = 0;
    bool running_ = false;
    bool truncated_ = false;
    bool native_debug_ = false;
    bool entry_pending_ = false;
    struct SoftwareBreakpoint { unsigned char byte; DWORD64 module; };
    std::map<DWORD64, SoftwareBreakpoint> source_breakpoints_;
    std::set<DWORD> threads_;
    std::vector<HANDLE> rearm_suspended_;
    void ReleaseRearmThreads() noexcept;
    bool HoldRearmThreads(DWORD owner);
    bool RestoreSourceBreakpoint() noexcept;
    bool RearmSourceBreakpoint() noexcept;
    void CancelStep() noexcept;
    void LoadSymbols(HANDLE file, DWORD64 base);
    void CleanupSymbols() noexcept;
    bool symbols_ = false;
    std::wstring symbol_path_;
    DWORD64 rearm_address_ = 0;
    DWORD rearm_thread_ = 0;
    bool step_stop_ = false;
    bool break_on_exception_ = true;
    bool exception_stop_ = false;
    struct StepPlan {
        NativeStep mode;
        DWORD thread;
        bool instruction;
        std::optional<std::pair<std::wstring, DWORD>> source;
        std::vector<DWORD64> stack;
        DWORD64 rsp;
        unsigned budget = 100000;
    };
    std::optional<StepPlan> step_plan_;
    DWORD64 step_return_ = 0;
    DWORD step_return_thread_ = 0;
    bool SetStepReturn(DWORD64 address) noexcept;
    bool FinishStep();
    DWORD breakpoint_thread_ = 0;
    bool breakpoint_stop_ = false;
    DWORD stepping_thread_ = 0;
    std::optional<DEBUG_EVENT> debug_stop_;
    std::string output_;
};

} // namespace winand::devtools
