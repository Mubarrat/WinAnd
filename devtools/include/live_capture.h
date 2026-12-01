#pragma once

#include <windows.h>
#include <filesystem>
#include <optional>
#include <vector>
#include <string>
#include <map>
#include <set>
#include <string_view>
#include <cstdint>
#include <tuple>
#include "elf_symbols.h"
#include "source_paths.h"
#include "pdb_locations.h"

namespace winand::devtools {

enum class NativeStep { Into, Over, Out };

struct NativeFrame { DWORD64 pc, stack, frame; CONTEXT registers; bool registers_valid; };

struct NativeLocal { std::wstring name, value; DWORD64 address = 0, module = 0; ULONG type = 0; bool expandable = false; std::wstring type_name; DWORD64 pointee = 0, byte_size = 0; DWORD thread = 0; std::wstring unavailable_reason; uint32_t codeview_type = 0; };
struct NativeModule { DWORD64 base; std::wstring path; DWORD64 size = 0; std::wstring symbols, pdb; bool guest = false; };

struct NativeSymbol { std::wstring name; DWORD64 address, size; ULONG flags; };
struct NativeSymbolPage { std::vector<NativeSymbol> symbols; bool more = false; };

struct NativeDataBreakpoint { DWORD64 address; unsigned size; bool read_write; };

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
    void Attach(DWORD pid, const std::wstring& symbol_path = {});
    bool Detach() noexcept;
    bool EndForRestart() noexcept;
    bool OwnsLaunch() const noexcept { return owns_launch_; }
    std::optional<DEBUG_EVENT> PollDebugStop(bool watch_modules = false);
    bool ContinueDebugStop(bool single_step = false) noexcept;
    bool ContinueFilteredBreakpoint() noexcept { return ContinueDebugStop(step_plan_.has_value() && !step_return_); }
    void DiscardStep() noexcept { CancelStep(); }
    bool Step(NativeStep mode, bool instruction = false);
    bool Pause(DWORD thread = 0);
    bool SetDataBreakpoints(DWORD thread, const std::vector<NativeDataBreakpoint>& points);
    bool IsDataBreakpointStop() const noexcept { return data_stop_; }
    bool IsPauseStop() const noexcept { return pause_stop_; }
    bool IsSoftwareBreakpointStop() const noexcept { return breakpoint_stop_ && rearm_address_ != 0; }
    std::string ReadMemory(DWORD64 address, size_t count) const;
    size_t WriteMemory(DWORD64 address, std::string_view bytes, bool allow_partial);
    std::vector<NativeModule> NativeModules() const;
    NativeSymbolPage NativeSymbols(DWORD64 module, const std::wstring& filter, size_t offset, size_t count) const;
    std::vector<std::wstring> NativeLoadedSources() const;
    std::optional<DWORD64> ResolveFunction(const std::wstring& name) const;
    NativeLocal SetNativeValue(const NativeLocal& variable, std::wstring_view value);
    std::vector<NativeLocal> NativeChildren(const NativeLocal& variable, size_t start, size_t count) const;

    const std::set<DWORD>& NativeThreads() const noexcept { return threads_; }
    bool SetSourceBreakpoint(DWORD64 address, bool enabled);
    bool HasSourceBreakpoint(DWORD64 address) const noexcept { return source_breakpoints_.count(address) != 0; }
    void BreakOnUnhandledException(bool enable) noexcept { break_on_exception_ = enable; }
    bool IsExceptionStop() const noexcept { return exception_stop_; }
    std::optional<EXCEPTION_DEBUG_INFO> ExceptionInfo() const;
    std::vector<NativeLocal> NativeLocals(DWORD thread, unsigned frame) const;
    bool IsStepStop() const noexcept { return step_stop_; }
    std::vector<DWORD64> NativeStack(DWORD thread = 0) const;
    std::vector<NativeFrame> NativeFrames(DWORD thread = 0) const;
    void SetSourcePaths(SourcePaths paths) { source_paths_ = std::move(paths); source_validation_.clear(); }
    std::wstring NativeFunction(DWORD64 address) const;
    std::optional<std::pair<std::wstring, DWORD>> NativeSource(DWORD64 address) const;
    CONTEXT NativeRegisters(DWORD thread = 0) const;
    std::vector<NativeInstruction> Disassemble(DWORD64 address, unsigned count) const;
    std::vector<DWORD64> ResolveSourceLines(const std::wstring& path, DWORD line) const;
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
    std::map<DWORD64, std::wstring> modules_;
    struct GuestModule { DWORD64 size; std::wstring path; mutable std::optional<ElfSymbols> symbols; mutable bool attempted = false; };
    std::map<DWORD64, GuestModule> guest_modules_;
    bool HandleGuestMapping(const DEBUG_EVENT& event);
    const ElfSymbols* GuestSymbols(const GuestModule& module) const;

    std::set<DWORD> pause_existing_;
    DWORD pause_target_ = 0, pause_helper_ = 0;
    DWORD64 pause_entry_ = 0, pause_break_ = 0;
    bool pause_pending_ = false, pause_stop_ = false;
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
    SourcePaths source_paths_;
    struct SourceValidation {
        std::filesystem::file_time_type modified;
        std::uintmax_t size;
        bool matches;
    };
    mutable std::map<std::tuple<DWORD64, std::wstring, std::wstring, bool, unsigned, std::vector<uint8_t>>, SourceValidation> source_validation_;
    mutable std::map<DWORD64, std::optional<PdbLocations>> pdb_locations_;
    const PdbLocations* NativePdb(DWORD64 module) const;
    mutable std::map<DWORD64, std::vector<std::pair<uint32_t,uint32_t>>> pdb_sections_;
    const std::vector<std::pair<uint32_t,uint32_t>>& NativePeSections(DWORD64 module) const;
    std::optional<std::pair<uint16_t,uint32_t>> NativePdbSection(DWORD64 module, DWORD64 pc) const;
    std::optional<PdbSourceLine> NativePdbLine(DWORD64 pc) const;
    std::vector<PdbLocalLocation> NativePdbLocations(DWORD64 pc) const;
    bool MatchesSource(DWORD64 module, const std::wstring& recorded, const std::wstring& mapped, bool require_checksum = false, const PdbSourceLine* raw = nullptr) const;
    std::optional<std::wstring> ResolveRecordedSource(DWORD64 module, const std::wstring& recorded, const PdbSourceLine* raw = nullptr) const;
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
        DWORD64 caller_sp;
        unsigned budget = 100000;
    };
    std::optional<StepPlan> step_plan_;
    DWORD64 step_return_ = 0;
    DWORD step_return_thread_ = 0;
    bool SetStepReturn(DWORD64 address) noexcept;
    bool FinishStep();
    DWORD data_thread_ = 0;
    unsigned data_count_ = 0;
    bool data_stop_ = false;
    DWORD breakpoint_thread_ = 0;
    bool breakpoint_stop_ = false;
    DWORD stepping_thread_ = 0;
    std::optional<DEBUG_EVENT> debug_stop_;
    std::string output_;
};

} // namespace winand::devtools
