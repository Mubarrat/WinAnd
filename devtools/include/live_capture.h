#pragma once

#include <windows.h>
#include <filesystem>
#include <optional>
#include <vector>
#include <string>

namespace winand::devtools {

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

    void Launch(const std::filesystem::path& path, bool native_debug = false, unsigned short java_port = 0);
    std::optional<DEBUG_EVENT> PollDebugStop();
    bool ContinueDebugStop(bool single_step = false) noexcept;
    std::vector<DWORD64> NativeStack() const;
    CONTEXT NativeRegisters() const;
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
    DWORD64 source_breakpoint_ = 0;
    unsigned char source_byte_ = 0;
    bool RestoreSourceBreakpoint() noexcept;
    DWORD breakpoint_thread_ = 0;
    bool breakpoint_stop_ = false;
    DWORD stepping_thread_ = 0;
    std::optional<DEBUG_EVENT> debug_stop_;
    std::string output_;
};

} // namespace winand::devtools
