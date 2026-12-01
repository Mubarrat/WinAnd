#include "process_inspector.h"
#include "devtools_vfs_snapshot.h"
#include "package_file.h"
#include "debug_values.h"

#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <stdexcept>
#include <memory>
#include <iterator>

namespace winand::devtools {
namespace {
using Object = Value::Object;
struct Closer { void operator()(HANDLE h) const noexcept { if (h && h != INVALID_HANDLE_VALUE) ::CloseHandle(h); } };
using Handle = std::unique_ptr<void, Closer>;
uint64_t Ticks(FILETIME time) { return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime; }
double Milliseconds(FILETIME time) { return static_cast<double>(Ticks(time)) / 10000.0; }
std::wstring ImagePath(HANDLE process) {
    std::wstring path(32768, L'\0'); DWORD length = static_cast<DWORD>(path.size());
    if (!::QueryFullProcessImageNameW(process, 0, path.data(), &length)) return {};
    path.resize(length); return path;
}
struct WindowQuery { DWORD pid; Value::Array windows; bool failed = false; };
BOOL CALLBACK CollectWindow(HWND window, LPARAM param) {
    auto& query = *reinterpret_cast<WindowQuery*>(param);
    DWORD owner = 0; ::GetWindowThreadProcessId(window, &owner);
    if (owner != query.pid) return TRUE;
    try {
        if (query.windows.size() >= 512) return FALSE;
        wchar_t title[1024]{}, cls[256]{};
        ::GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        ::GetClassNameW(window, cls, static_cast<int>(std::size(cls)));
        RECT rect{}; const bool bounds = ::GetWindowRect(window, &rect) != FALSE;
        Object item{{L"handle", Value{HexAddress(reinterpret_cast<uintptr_t>(window))}}, {L"title", Value{std::wstring(title)}},
            {L"class", Value{std::wstring(cls)}}, {L"visible", Value{::IsWindowVisible(window) != FALSE}},
            {L"enabled", Value{::IsWindowEnabled(window) != FALSE}}, {L"minimized", Value{::IsIconic(window) != FALSE}}};
        if (bounds) item.emplace(L"bounds", Value{Object{{L"x",Value{double(rect.left)}}, {L"y",Value{double(rect.top)}},
            {L"width",Value{double(rect.right)-rect.left}}, {L"height",Value{double(rect.bottom)-rect.top}}}});
        query.windows.emplace_back(std::move(item));
        return TRUE;
    } catch (...) { query.failed = true; return FALSE; }
}
} // namespace

ProcessInspector::ProcessInspector(DWORD pid) : pid_(pid) {
    if (!pid) throw std::runtime_error("Invalid process ID");
    process_ = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid);
    if (!process_) process_ = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process_) throw std::runtime_error("Cannot open process for read-only inspection");
}
ProcessInspector::~ProcessInspector() { if (process_) ::CloseHandle(process_); }
bool ProcessInspector::Running() const noexcept { return ::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }

Object ProcessInspector::Metrics() const {
    Object result{{L"pid", Value{double(pid_)}}, {L"running", Value{Running()}}, {L"monotonicMs", Value{double(::GetTickCount64())}}};
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (::GetProcessTimes(process_, &creation, &exit, &kernel, &user)) {
        result.emplace(L"kernelCpuMs", Value{Milliseconds(kernel)}); result.emplace(L"userCpuMs", Value{Milliseconds(user)});
        result.emplace(L"creationFileTime", Value{std::to_wstring(Ticks(creation))});
    }
    PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb = sizeof(memory);
    if (::GetProcessMemoryInfo(process_, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        result.emplace(L"workingSetBytes", Value{double(memory.WorkingSetSize)});
        result.emplace(L"privateBytes", Value{double(memory.PrivateUsage)});
        result.emplace(L"peakWorkingSetBytes", Value{double(memory.PeakWorkingSetSize)});
        result.emplace(L"pageFaults", Value{double(memory.PageFaultCount)});
    }
    IO_COUNTERS io{};
    if (::GetProcessIoCounters(process_, &io)) {
        result.emplace(L"readBytes", Value{double(io.ReadTransferCount)}); result.emplace(L"writeBytes", Value{double(io.WriteTransferCount)});
        result.emplace(L"readOperations", Value{double(io.ReadOperationCount)}); result.emplace(L"writeOperations", Value{double(io.WriteOperationCount)});
    }
    DWORD handles = 0; if (::GetProcessHandleCount(process_, &handles)) result.emplace(L"handleCount", Value{double(handles)});
    Handle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    Value::Array threads;
    if (snapshot.get() != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
        if (::Thread32First(snapshot.get(), &entry)) do {
            if (entry.th32OwnerProcessID != pid_) continue;
            Object row{{L"id",Value{double(entry.th32ThreadID)}}};
            Handle thread(::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID));
            if (thread && ::GetProcessIdOfThread(thread.get()) == pid_ && ::GetThreadTimes(thread.get(), &creation, &exit, &kernel, &user)) {
                row.emplace(L"creationFileTime", Value{std::to_wstring(Ticks(creation))});
                row.emplace(L"kernelCpuMs", Value{Milliseconds(kernel)}); row.emplace(L"userCpuMs", Value{Milliseconds(user)});
            }
            threads.emplace_back(std::move(row));
            if (threads.size() >= 2048) { result.emplace(L"threadsTruncated", Value{true}); break; }
        } while (::Thread32Next(snapshot.get(), &entry));
        result.emplace(L"threads", Value{std::move(threads)});
    }
    return result;
}
Value::Array ProcessInspector::Windows() const {
    if (!Running()) return {};
    WindowQuery query{pid_}; ::EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(&query));
    if (query.failed) throw std::runtime_error("Cannot enumerate windows");
    return std::move(query.windows);
}
Value::Array ProcessInspector::Modules() const {
    if (!Running()) return {};
    Handle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid_));
    if (snapshot.get() == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot enumerate PE modules (access denied or target exited)");
    MODULEENTRY32W entry{}; entry.dwSize = sizeof(entry); Value::Array result;
    if (::Module32FirstW(snapshot.get(), &entry)) do {
        result.emplace_back(Object{{L"name", Value{std::wstring(entry.szModule)}}, {L"path", Value{std::wstring(entry.szExePath)}},
            {L"base", Value{HexAddress(reinterpret_cast<uintptr_t>(entry.modBaseAddr))}}, {L"size", Value{double(entry.modBaseSize)}}});
    } while (result.size() < 4096 && ::Module32NextW(snapshot.get(), &entry));
    return result;
}
Value::Array ProcessInspector::SampleInstructionPointers(size_t& cursor) const {
    // Explicitly enabled wall-clock sampling, not CPU event sampling. Never
    // suspend ourselves, or hold a thread while calling DbgHelp/allocating.
    if (!Running() || pid_ == ::GetCurrentProcessId()) return {};
    BOOL wow64 = FALSE;
    if (!::IsWow64Process(process_, &wow64) || wow64) throw std::runtime_error("Instruction sampling requires an x64 target");
    Handle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (snapshot.get() == INVALID_HANDLE_VALUE) return {};
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    std::vector<DWORD> ids;
    if (::Thread32First(snapshot.get(), &entry)) do {
        if (entry.th32OwnerProcessID == pid_) ids.push_back(entry.th32ThreadID);
    } while (ids.size() < 4096 && ::Thread32Next(snapshot.get(), &entry));
    Value::Array samples;
    if (ids.empty()) return samples;
    cursor %= ids.size();
    const auto count = (std::min)(size_t(64), ids.size());
    for (size_t n = 0; n < count; ++n) {
        const auto id = ids[(cursor+n) % ids.size()];
        Handle thread(::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id));
        if (!thread || ::GetProcessIdOfThread(thread.get()) != pid_) continue;
        const auto suspended = ::SuspendThread(thread.get());
        if (suspended == MAXDWORD) continue;
        CONTEXT context{}; context.ContextFlags = CONTEXT_CONTROL;
        const bool got = ::GetThreadContext(thread.get(), &context) != FALSE;
        const auto resumed = ::ResumeThread(thread.get());
        if (resumed == MAXDWORD && Running()) throw std::runtime_error("Could not release a sampled thread; stop profiling and inspect target state");
        if (!got) continue;
        samples.emplace_back(Object{{L"threadId",Value{double(id)}}, {L"pc",Value{HexAddress(context.Rip)}},
            {L"alreadySuspended",Value{suspended != 0}}});
    }
    cursor = (cursor + count) % ids.size();
    return samples;
}
Object ProcessInspector::Vfs() const {
    const auto snapshot = winand::devtools_telemetry::ReadVfsSnapshot(process_, pid_);
    if (!snapshot) return {{L"available",Value{false}}, {L"reason",Value{std::wstring(L"Guest VFS is not initialized or runtime inspection is disabled.")}}};
    Value::Array mounts;
    for (uint32_t i = 0; i < snapshot->count; ++i) {
        const auto& mount = snapshot->mounts[i];
        mounts.emplace_back(Object{{L"guest",Value{std::wstring(mount.guest)}}, {L"host",Value{std::wstring(mount.host)}}});
    }
    return {{L"available",Value{true}}, {L"version",Value{double(snapshot->version)}}, {L"dropped",Value{double(snapshot->dropped)}}, {L"mounts",Value{std::move(mounts)}}};
}
Object ProcessInspector::VfsDirectory(const std::wstring& guest, size_t offset, size_t count) const {
    // Only enumerate metadata in local, host-backed mounts explicitly published
    // by this runtime. Never follow UNC/device names or reparse points.
    if (guest.empty() || guest.size() > 4096 || guest.front() != L'/' || guest.find(L'\0') != guest.npos ||
        guest.find_first_of(L"\\:*?\"<>|") != guest.npos || offset > 1000000 || !count || count > 256)
        throw std::runtime_error("Invalid guest directory or page");
    std::vector<std::wstring> components;
    for (size_t start = 1; start <= guest.size();) {
        const auto slash = guest.find(L'/', start);
        const auto part = guest.substr(start, slash == guest.npos ? slash : slash-start);
        if ((!part.empty() && (part.back() == L'.' || part.back() == L' ')) || std::any_of(part.begin(), part.end(), [](wchar_t c) { return c < 32; }))
            throw std::runtime_error("Relative guest path components are not permitted");
        if (!part.empty()) components.push_back(part);
        if (slash == guest.npos) break;
        start = slash + 1;
    }
    std::wstring normalized;
    for (const auto& part : components) normalized += L"/" + part;
    if (normalized.empty()) normalized = L"/";
    const auto snapshot = winand::devtools_telemetry::ReadVfsSnapshot(process_, pid_);
    if (!snapshot) throw std::runtime_error("Target has no VFS snapshot");
    if (snapshot->dropped) throw std::runtime_error("Mount table is incomplete; cannot safely resolve a guest directory");
    std::wstring mount, host;
    for (uint32_t i = 0; i < snapshot->count; ++i) {
        const std::wstring candidate(snapshot->mounts[i].guest);
        if (candidate.empty() || candidate.size() < mount.size()) continue;
        if (normalized == candidate || (normalized.starts_with(candidate) && normalized.size() > candidate.size() && normalized[candidate.size()] == L'/')) {
            mount = candidate; host = snapshot->mounts[i].host;
        }
    }
    if (mount.empty() || host.empty()) throw std::runtime_error("Directory is not on a published host-backed guest mount");
    if (host.starts_with(L"\\\\?\\")) host.erase(0,4);
    if (host.size() < 3 || host[1] != L':' || (host[2] != L'\\' && host[2] != L'/') ||
        !((host[0] >= L'A' && host[0] <= L'Z') || (host[0] >= L'a' && host[0] <= L'z')))
        throw std::runtime_error("Only local drive-backed mount paths may be browsed");
    std::filesystem::path directory(host);
    if (!directory.is_absolute()) throw std::runtime_error("Mount host path is not absolute");
    auto suffix = normalized.substr(mount.size());
    if (!suffix.empty()) directory /= std::filesystem::path(suffix.substr(1));
    // Reject parent components in the host path as well, and verify each
    // component before enumeration. This is not an access-control boundary.
    std::filesystem::path prefix = directory.root_path();
    const auto drive_type = ::GetDriveTypeW(prefix.c_str());
    if (drive_type != DRIVE_FIXED && drive_type != DRIVE_REMOVABLE && drive_type != DRIVE_RAMDISK && drive_type != DRIVE_CDROM)
        throw std::runtime_error("Network or unavailable drive");
    for (const auto& part : directory.relative_path()) {
        const auto name = part.wstring();
        if (name.empty() || name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":*?\"<>|") != name.npos)
            throw std::runtime_error("Noncanonical mount path");
        prefix /= part;
        const DWORD attributes = ::GetFileAttributesW(prefix.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Missing directory or reparse point in mount path");
    }
    WIN32_FIND_DATAW data{};
    const auto pattern = directory / L"*";
    struct FindHandle { HANDLE value; ~FindHandle() { if (value != INVALID_HANDLE_VALUE) ::FindClose(value); } } scan{::FindFirstFileW(pattern.c_str(), &data)};
    Value::Array entries;
    bool more = false;
    size_t seen = 0;
    if (scan.value != INVALID_HANDLE_VALUE) { do {
        const std::wstring name(data.cFileName);
        if (name == L"." || name == L"..") continue;
        if (seen++ < offset) continue;
        if (entries.size() >= count) { more = true; break; }
        entries.emplace_back(Object{{L"name",Value{name}}, {L"directory",Value{(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0}},
            {L"reparsePoint",Value{(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0}},
            {L"bytes",Value{double((uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow)}}});
    } while (::FindNextFileW(scan.value, &data));
        if (!more && ::GetLastError() != ERROR_NO_MORE_FILES) throw std::runtime_error("Guest directory enumeration failed");
    } else if (::GetLastError() != ERROR_FILE_NOT_FOUND) throw std::runtime_error("Cannot enumerate guest directory");
    const auto next = offset + entries.size();
    return {{L"guest",Value{normalized}}, {L"mount",Value{mount}}, {L"entries",Value{std::move(entries)}},
        {L"nextOffset",Value{double(next)}}, {L"hasMore",Value{more}}};
}
Object ProcessInspector::Application() const {
    Object result{{L"pid",Value{double(pid_)}}, {L"running",Value{Running()}}, {L"executable",Value{ImagePath(process_)}}};
    return result;
}
Object InspectPackage(const std::filesystem::path& path) {
    const winand::PackageFile file(path);
    const auto packages = winand::embedded_packages(file.bytes());
    Value::Array result;
    for (const auto& package : packages) {
        result.emplace_back(Object{{L"name",Value{package.name}}, {L"bytes",Value{double(package.bytes.size())}}});
    }
    return {{L"path",Value{path.wstring()}}, {L"fileBytes",Value{double(file.bytes().size())}}, {L"packages",Value{std::move(result)}}};
}

} // namespace winand::devtools
