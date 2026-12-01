#include "live_capture.h"

#include <algorithm>
#include <stdexcept>
#include <cwchar>

namespace winand::devtools {

bool LiveCapture::Pause(DWORD thread) {
    if (!native_debug_ || !running_ || StoppedThread() || entry_pending_ || pause_pending_ || rearm_address_ || threads_.empty()) return false;
    if (thread && !threads_.count(thread)) return false;
    // Identify the remote debug-break helper using the target's ntdll image base.
    // Do not mistake a regular application breakpoint for a pause request.
    const auto ntdll = ::GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;
    const auto entry = ::GetProcAddress(ntdll, "DbgUiRemoteBreakin");
    const auto trap = ::GetProcAddress(ntdll, "DbgBreakPoint");
    if (!entry || !trap) return false;
    for (const auto& [base, path] : modules_) {
        if (_wcsicmp(std::filesystem::path(path).filename().c_str(), L"ntdll.dll") != 0) continue;
        pause_entry_ = base + (reinterpret_cast<DWORD64>(entry) - reinterpret_cast<DWORD64>(ntdll));
        pause_break_ = base + (reinterpret_cast<DWORD64>(trap) - reinterpret_cast<DWORD64>(ntdll));
        pause_existing_ = threads_;
        pause_target_ = thread ? thread : *threads_.begin();
        pause_helper_ = 0;
        if (::DebugBreakProcess(process_)) { pause_pending_ = true; return true; }
        pause_existing_.clear(); pause_target_ = 0;
        return false;
    }
    return false;
}

std::string LiveCapture::ReadMemory(DWORD64 address, size_t count) const {
    if (!StoppedThread() || count > 65536 || (count && address > UINT64_MAX - (count - 1)))
        throw std::runtime_error("Memory inspection requires a stopped native process and a valid range (64 KiB maximum).");
    std::string result(count, '\0');
    size_t copied = 0;
    while (copied < count) {
        MEMORY_BASIC_INFORMATION info{};
        const auto current = address + copied;
        if (!::VirtualQueryEx(process_, reinterpret_cast<void*>(current), &info, sizeof(info)) || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
        const auto base = reinterpret_cast<DWORD64>(info.BaseAddress);
        const auto span = info.RegionSize - static_cast<size_t>(current - base);
        const auto chunk = (std::min)(count - copied, span);
        SIZE_T read = 0;
        const bool success = ::ReadProcessMemory(process_, reinterpret_cast<void*>(current), result.data() + copied, chunk, &read) != FALSE;
        copied += read;
        if (!success || read != chunk) break;
    }
    result.resize(copied);
    for (auto it = source_breakpoints_.lower_bound(address); it != source_breakpoints_.end() && it->first - address < copied; ++it)
        result[static_cast<size_t>(it->first - address)] = static_cast<char>(it->second.byte);
    return result;
}

size_t LiveCapture::WriteMemory(DWORD64 address, std::string_view bytes, bool allow_partial) {
    if (!StoppedThread() || bytes.size() > 65536 || (!bytes.empty() && address > UINT64_MAX - (bytes.size() - 1)))
        throw std::runtime_error("Memory writes require a stopped native process and a valid range (64 KiB maximum).");
    if (bytes.empty()) return 0;
    const auto trap = source_breakpoints_.lower_bound(address);
    if (trap != source_breakpoints_.end() && trap->first - address < bytes.size())
        throw std::runtime_error("Memory write overlaps an installed software breakpoint.");
    // Only modify already-writable, committed pages. Never change page protection implicitly.
    size_t writable = 0;
    while (writable < bytes.size()) {
        MEMORY_BASIC_INFORMATION info{};
        const auto current = address + writable;
        if (!::VirtualQueryEx(process_, reinterpret_cast<void*>(current), &info, sizeof(info)) || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) break;
        const auto protection = info.Protect & 0xff;
        if (protection != PAGE_READWRITE && protection != PAGE_WRITECOPY && protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY) break;
        const auto base = reinterpret_cast<DWORD64>(info.BaseAddress);
        writable += (std::min)(bytes.size() - writable, info.RegionSize - static_cast<size_t>(current - base));
    }
    if (!allow_partial && writable != bytes.size()) throw std::runtime_error("Memory range is not completely writable.");
    if (!writable) return 0;
    SIZE_T written = 0;
    const bool success = ::WriteProcessMemory(process_, reinterpret_cast<void*>(address), bytes.data(), writable, &written) != FALSE;
    if (written) ::FlushInstructionCache(process_, reinterpret_cast<void*>(address), written);
    if ((!success || written != bytes.size()) && !allow_partial)
        throw std::runtime_error("Memory write did not complete; target memory may have been partially modified.");
    return written;
}

bool LiveCapture::SetDataBreakpoints(DWORD thread, const std::vector<NativeDataBreakpoint>& points) {
    if (!StoppedThread() || points.size() > 2) return false;
    if (points.empty() && !data_thread_) return true;
    if (points.empty()) thread = data_thread_;
    if (!thread || !threads_.count(thread) || (data_thread_ && data_thread_ != thread)) return false;
    const HANDLE handle = ::OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT,FALSE,thread);
    if (!handle) return false;
    struct Close { HANDLE handle; ~Close() { ::CloseHandle(handle); } } close{handle};
    CONTEXT context{}; context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!::GetThreadContext(handle,&context)) return false;
    // DR0 belongs to the instruction breakpoint and DR1 to the step controller.
    // DR2/DR3 are usable only if not already owned by another component.
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned slot = i+2, enable = slot*2, control = 16+slot*4;
        if (i >= data_count_ && (context.Dr7 & (3ULL << enable))) {
            if (i < points.size()) return false;
            continue;
        }
        if (i >= data_count_ && i >= points.size()) continue;
        auto& address = i == 0 ? context.Dr2 : context.Dr3;
        context.Dr7 &= ~((3ULL << enable) | (15ULL << control));
        context.Dr6 &= ~(1ULL << slot);
        address = 0;
        if (i >= points.size()) continue;
        const auto& point = points[i];
        unsigned length = 0;
        switch (point.size) { case 1: length = 0; break; case 2: length = 1; break; case 4: length = 3; break; case 8: length = 2; break; default: return false; }
        if (!point.address || point.address % point.size) return false;
        address = point.address;
        context.Dr7 |= (1ULL << enable) | (static_cast<DWORD64>((point.read_write ? 3 : 1) | (length << 2)) << control);
    }
    if (!::SetThreadContext(handle,&context)) return false;
    data_count_ = static_cast<unsigned>(points.size()); data_thread_ = points.empty() ? 0 : thread;
    return true;
}

} // namespace winand::devtools
