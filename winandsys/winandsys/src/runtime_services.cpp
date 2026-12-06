#include "winand/runtime_services.h"

#include <windows.h>

#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

namespace winand::ipc {
namespace {
namespace fs = std::filesystem;
struct CloseHandleDeleter {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;
constexpr uint32_t service_magic = 0x31535657; // WVS1
constexpr size_t max_path_chars = 32767;
struct Record {
    uint32_t magic;
    uint32_t enabled;
    uint64_t revision;
};

fs::path Config(const fs::path& root, const std::wstring& name) {
    return root / L"services" / (NormalizeServiceName(name) + L".bin");
}

std::wstring StopEvent(const std::wstring& alias, const std::wstring& name) {
    return L"Local\\" + alias + L".Service." + NormalizeServiceName(name);
}

RuntimeService Read(const fs::path& file) {
    const auto size = fs::file_size(file);
    if (size <= sizeof(Record) || size > sizeof(Record) + max_path_chars * sizeof(wchar_t) ||
        (size - sizeof(Record)) % sizeof(wchar_t))
        throw std::runtime_error("Invalid runtime service file size");
    std::ifstream stream(file, std::ios::binary);
    Record header{};
    std::wstring path((size - sizeof(header)) / sizeof(wchar_t), L'\0');
    if (!stream.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        !stream.read(reinterpret_cast<char*>(path.data()), path.size() * sizeof(wchar_t)) ||
        header.magic != service_magic || header.enabled > 1 ||
        path.find_first_of(std::wstring_view(L"\0\"\r\n", 4)) != path.npos ||
        !fs::path(path).is_absolute())
        throw std::runtime_error("Invalid runtime service record");
    return {NormalizeServiceName(file.stem().wstring()), fs::path(path),
            header.enabled != 0, header.revision};
}

struct Child {
    Handle job;
    Handle process;
    Handle stop;
    ULONGLONG stop_deadline{};
};

Child Launch(const RuntimeService& entry, const fs::path& root, const std::wstring& alias) {
    Child child;
    child.job.reset(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const auto stop_name = StopEvent(alias, entry.name);
    child.stop.reset(CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str()));
    if (!child.stop || !child.job ||
        !SetInformationJobObject(child.job.get(), JobObjectExtendedLimitInformation, &limit, sizeof(limit)))
        throw std::runtime_error("Cannot initialize runtime service job");
    if (!ResetEvent(child.stop.get()) ||
        !SetEnvironmentVariableW(L"WINAND_SERVICE_RUNTIME", (root / L"bin").c_str()))
        throw std::runtime_error("Cannot set runtime service environment");
    if (!SetEnvironmentVariableW(L"WINAND_SERVICE_STOP_EVENT", stop_name.c_str())) {
        SetEnvironmentVariableW(L"WINAND_SERVICE_RUNTIME", nullptr);
        throw std::runtime_error("Cannot set runtime service stop event");
    }
    const auto working = entry.executable.parent_path();
    auto command = L'"' + entry.executable.wstring() + L'"';
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(entry.executable.c_str(), command.data(), nullptr, nullptr, FALSE,
        CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, working.c_str(), &startup, &process);
    SetEnvironmentVariableW(L"WINAND_SERVICE_STOP_EVENT", nullptr);
    SetEnvironmentVariableW(L"WINAND_SERVICE_RUNTIME", nullptr);
    if (!started) throw std::runtime_error("Cannot create runtime service process");
    child.process.reset(process.hProcess);
    const Handle thread(process.hThread);
    if (!AssignProcessToJobObject(child.job.get(), child.process.get()) ||
        ResumeThread(thread.get()) == DWORD(-1)) {
        TerminateProcess(child.process.get(), 1);
        throw std::runtime_error("Cannot start runtime service process in its job");
    }
    return child;
}
} // namespace

std::wstring NormalizeServiceName(std::wstring name) {
    if (name.empty() || name.size() > 80 ||
        name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != name.npos ||
        name.back() == L'.')
        throw std::runtime_error("Expected a service name with 1–80 ASCII letters, digits, dots, underscores or hyphens");
    for (wchar_t& ch : name)
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    const auto stem = name.substr(0, name.find(L'.'));
    if (stem == L"con" || stem == L"prn" || stem == L"aux" || stem == L"nul" ||
        (stem.size() == 4 && (stem.starts_with(L"com") || stem.starts_with(L"lpt")) &&
         stem.back() >= L'0' && stem.back() <= L'9'))
        throw std::runtime_error("Reserved Windows service filename");
    return name;
}

std::vector<RuntimeService> ReadRuntimeServices(const fs::path& root) {
    const auto dir = root / L"services";
    std::vector<RuntimeService> entries;
    if (!fs::exists(dir)) return entries;
    for (const auto& file : fs::directory_iterator(dir)) {
        if (!file.is_regular_file() || file.path().extension() != L".bin") continue;
        try {
            entries.push_back(Read(file.path()));
        } catch (const std::exception& error) {
            std::cerr << "WinAnd service configuration: " << error.what() << '\n';
        }
    }
    return entries;
}

void WriteRuntimeService(const fs::path& root, const RuntimeService& entry, bool replace) {
    const auto path = entry.executable.wstring();
    if (path.empty() || path.size() > max_path_chars || !entry.executable.is_absolute() ||
        path.find_first_of(std::wstring_view(L"\0\"\r\n", 4)) != path.npos)
        throw std::runtime_error("Invalid service executable path");
    const auto destination = Config(root, entry.name);
    fs::create_directories(destination.parent_path());
    auto temp = destination;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L".tmp";
    try {
        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
        const Record header{service_magic, entry.enabled ? 1u : 0u, entry.revision};
        stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
        stream.write(reinterpret_cast<const char*>(path.data()), path.size() * sizeof(wchar_t));
        stream.close();
        if (!stream || !MoveFileExW(temp.c_str(), destination.c_str(),
                MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0)))
            throw std::runtime_error("Cannot publish runtime service configuration");
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

void RemoveRuntimeService(const fs::path& root, const std::wstring& name) {
    if (!fs::remove(Config(root, name))) throw std::runtime_error("Service is not registered");
}

bool RuntimeServiceRunning(const std::wstring& alias, const std::wstring& name) {
    const Handle event(OpenEventW(SYNCHRONIZE, FALSE, StopEvent(alias, name).c_str()));
    return static_cast<bool>(event);
}

struct RuntimeServices::State {
    struct Entry {
        RuntimeService config;
        Child child;
    };
    fs::path root;
    std::wstring alias;
    std::map<std::wstring, Entry> entries;
};

RuntimeServices::RuntimeServices(fs::path root, std::wstring alias)
    : state_(new State{std::move(root), std::move(alias), {}}) {}
RuntimeServices::~RuntimeServices() { delete state_; }

bool RuntimeServices::Refresh() {
    std::map<std::wstring, RuntimeService> configured;
    try {
        for (auto& entry : ReadRuntimeServices(state_->root))
            configured.emplace(entry.name, std::move(entry));
    } catch (const fs::filesystem_error&) {
        return !state_->entries.empty();
    }

    const auto now = GetTickCount64();
    bool running = false;
    for (auto it = state_->entries.begin(); it != state_->entries.end();) {
        auto& [name, entry] = *it;
        auto& child = entry.child;
        const auto wanted = configured.find(name);
        const bool changed = wanted == configured.end() || !wanted->second.enabled ||
            wanted->second.revision != entry.config.revision ||
            wanted->second.executable != entry.config.executable;
        if (child.process && WaitForSingleObject(child.process.get(), 0) == WAIT_OBJECT_0)
            child = {};
        if (changed && child.process && !child.stop_deadline) {
            SetEvent(child.stop.get());
            child.stop_deadline = now + 5000;
        }
        if (child.process && child.stop_deadline && now >= child.stop_deadline)
            child.job.reset();
        if (changed && !child.process)
            it = state_->entries.erase(it);
        else {
            running |= static_cast<bool>(child.process);
            ++it;
        }
    }
    for (const auto& [name, config] : configured) {
        if (!config.enabled) continue;
        auto [it, inserted] = state_->entries.try_emplace(name, State::Entry{config, {}});
        if (!inserted) continue;
        try {
            it->second.child = Launch(config, state_->root, state_->alias);
            running = true;
        } catch (const std::exception& error) {
            std::cerr << "WinAnd service startup: " << error.what() << '\n';
        }
    }
    return running;
}
} // namespace winand::ipc
