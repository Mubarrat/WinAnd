#include "service_commands.h"
#include "cli_output.h"

#include "encoding.h"
#include "stub/args.h"

#include <windows.h>
#include <winsvc.h>

#include <iostream>
#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {
namespace fs = std::filesystem;
constexpr std::wstring_view prefix = L"WinAnd.AppService.";

struct CloseService {
    void operator()(SC_HANDLE value) const { CloseServiceHandle(value); }
};
struct CloseKernel {
    void operator()(HANDLE value) const { CloseHandle(value); }
};
using Service = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, CloseService>;
using Handle = std::unique_ptr<void, CloseKernel>;

[[noreturn]] void Failed(const char* action, DWORD error = GetLastError()) {
    throw std::runtime_error(std::string(action) + " (Windows error " + std::to_string(error) + ")");
}

Service Manager(DWORD access) {
    Service manager(OpenSCManagerW(nullptr, nullptr, access));
    if (!manager)
        Failed("Cannot open the Service Control Manager");
    return manager;
}

std::wstring ServiceName(const std::string& input) {
    auto name = utf16(input);
    if (name.starts_with(prefix))
        name.erase(0, prefix.size());
    if (name.empty() || name.size() > 80 ||
        name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != name.npos)
        throw std::runtime_error("Service names must contain 1–80 ASCII letters, digits, dots, underscores or hyphens");
    return std::wstring(prefix) + name;
}

Service Open(const std::wstring& name, DWORD access) {
    const auto manager = Manager(SC_MANAGER_CONNECT);
    Service service(OpenServiceW(manager.get(), name.c_str(), access));
    if (!service)
        Failed("Cannot open the WinAnd service");
    return service;
}

SERVICE_STATUS_PROCESS Status(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS outcome{};
    DWORD received = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
            reinterpret_cast<BYTE*>(&outcome), sizeof(outcome), &received))
        Failed("Cannot query the service");
    return outcome;
}

const char* State(DWORD state) {
    switch (state) {
    case SERVICE_RUNNING: return "running";
    case SERVICE_STOPPED: return "stopped";
    case SERVICE_START_PENDING: return "starting";
    case SERVICE_STOP_PENDING: return "stopping";
    case SERVICE_PAUSED: return "paused";
    default: return "transitioning";
    }
}

void WaitFor(SC_HANDLE service, DWORD target) {
    const auto deadline = GetTickCount64() + 30000;
    for (;;) {
        const auto status = Status(service);
        if (status.dwCurrentState == target)
            return;
        if (target == SERVICE_RUNNING && status.dwCurrentState == SERVICE_STOPPED)
            Failed("The service stopped during startup", status.dwWin32ExitCode);
        if (GetTickCount64() >= deadline)
            Failed("Timed out waiting for the service", ERROR_TIMEOUT);
        Sleep(150);
    }
}

void Start(SC_HANDLE service) {
    if (Status(service).dwCurrentState == SERVICE_STOP_PENDING)
        WaitFor(service, SERVICE_STOPPED);
    if (!StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        Failed("Cannot start the service");
    WaitFor(service, SERVICE_RUNNING);
}

void Stop(SC_HANDLE service) {
    const auto state = Status(service).dwCurrentState;
    if (state == SERVICE_STOPPED)
        return;
    if (state == SERVICE_START_PENDING)
        WaitFor(service, SERVICE_RUNNING);
    SERVICE_STATUS status{};
    if (state != SERVICE_STOP_PENDING && !ControlService(service, SERVICE_CONTROL_STOP, &status) &&
        GetLastError() != ERROR_SERVICE_NOT_ACTIVE)
        Failed("Cannot stop the service");
    WaitFor(service, SERVICE_STOPPED);
}

std::wstring Quote(const fs::path& file) {
    return L'"' + file.wstring() + L'"';
}

void Register(const std::string& input, const std::string& user_name, bool manual) {
    const auto file = fs::canonical(fs::path(utf16(input)));
    if (!fs::is_regular_file(file) || _wcsicmp(file.extension().c_str(), L".exe"))
        throw std::runtime_error("Expected a service executable");
    const auto full = ServiceName(user_name.empty() ? encode_text(file.stem().wstring(), Encoding::Utf8) : user_name);
    const auto launcher = stub::CommandLine::ParseCurrentProcess().exe_path;
    const auto command = Quote(launcher) + L" service-host " + full + L' ' + Quote(file);
    const auto display = L"WinAnd: " + full.substr(prefix.size());
    const auto manager = Manager(SC_MANAGER_CREATE_SERVICE);
    Service service(CreateServiceW(manager.get(), full.c_str(), display.c_str(),
        SERVICE_CHANGE_CONFIG | SERVICE_START | DELETE, SERVICE_WIN32_OWN_PROCESS,
        manual ? SERVICE_DEMAND_START : SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
        command.c_str(), nullptr, nullptr, nullptr, L"NT AUTHORITY\\LocalService", nullptr));
    if (!service)
        Failed("Cannot register the service. Run WinAnd as administrator");
    SC_ACTION actions[]{{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 30000}, {SC_ACTION_NONE, 0}};
    SERVICE_FAILURE_ACTIONSW recovery{};
    recovery.dwResetPeriod = 86400;
    recovery.cActions = static_cast<DWORD>(std::size(actions));
    recovery.lpsaActions = actions;
    SERVICE_FAILURE_ACTIONS_FLAG failure{TRUE};
    if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_FAILURE_ACTIONS, &recovery) ||
        !ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &failure)) {
        const auto error = GetLastError();
        DeleteService(service.get());
        Failed("Cannot configure service recovery", error);
    }
    if (JsonMode())
        SetResult({{L"name", Value{full.substr(prefix.size())}}, {L"automatic", Value{!manual}}});
    else
        std::cout << encode_text(full.substr(prefix.size()), Encoding::Utf8) << '\n';
}

void List() {
    const auto manager = Manager(SC_MANAGER_ENUMERATE_SERVICE);
    std::vector<BYTE> buffer(65536);
    DWORD resume = 0;
    Value::Array services;
    for (;;) {
        DWORD needed = 0, count = 0;
        const bool done = EnumServicesStatusExW(manager.get(), SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
            SERVICE_STATE_ALL, buffer.data(), static_cast<DWORD>(buffer.size()), &needed, &count, &resume, nullptr);
        const auto error = GetLastError();
        if (!done && error != ERROR_MORE_DATA)
            Failed("Cannot enumerate services", error);
        const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buffer.data());
        for (DWORD index = 0; index < count; ++index) {
            const std::wstring_view name(entries[index].lpServiceName);
            if (!name.starts_with(prefix))
                continue;
            const auto state = State(entries[index].ServiceStatusProcess.dwCurrentState);
            if (JsonMode())
                services.push_back(Value{Value::Object{
                    {L"name", Value{std::wstring(name.substr(prefix.size()))}}, {L"state", Value{utf16(state)}}
                }});
            else
                std::cout << encode_text(name.substr(prefix.size()), Encoding::Utf8) << '\t' << state << '\n';
        }
        if (done) {
            if (JsonMode())
                SetResult({{L"services", Value{std::move(services)}}});
            return;
        }
        if (!count && needed > buffer.size())
            buffer.resize((std::min<DWORD>)(needed, 256 * 1024));
        else if (!count)
            Failed("Cannot enumerate services", ERROR_MORE_DATA);
    }
}

struct ServiceHost {
    SERVICE_STATUS_HANDLE status = nullptr;
    Handle stop;
    std::wstring name;
    fs::path executable;
};
ServiceHost* active = nullptr;

void Report(DWORD state, DWORD error = NO_ERROR, DWORD guest = 0) {
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    status.dwWin32ExitCode = error;
    status.dwServiceSpecificExitCode = guest;
    if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
        status.dwCheckPoint = 1;
        status.dwWaitHint = 15000;
    }
    SetServiceStatus(active->status, &status);
}

DWORD WINAPI Control(DWORD control, DWORD, void*, void*) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetEvent(active->stop.get());
        return NO_ERROR;
    }
    return control == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
    active->stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const auto event_error = active->stop ? NO_ERROR : GetLastError();
    active->status = RegisterServiceCtrlHandlerExW(active->name.c_str(), Control, nullptr);
    if (!active->status)
        return;
    if (!active->stop) {
        Report(SERVICE_STOPPED, event_error);
        return;
    }
    Report(SERVICE_START_PENDING);

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
        Report(SERVICE_STOPPED, GetLastError());
        return;
    }
    auto command = Quote(active->executable);
    const auto working = active->executable.parent_path();
    const auto stop_name = L"Local\\WinAnd.Service.Stop." + std::to_wstring(GetCurrentProcessId());
    const Handle guest_stop(CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str()));
    if (!guest_stop || !SetEnvironmentVariableW(L"WINAND_SERVICE_STOP_EVENT", stop_name.c_str())) {
        Report(SERVICE_STOPPED, GetLastError());
        return;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(active->executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, working.c_str(), &startup, &child)) {
        Report(SERVICE_STOPPED, GetLastError());
        return;
    }
    const Handle process(child.hProcess);
    const Handle thread(child.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        const auto error = GetLastError();
        TerminateProcess(process.get(), error);
        Report(SERVICE_STOPPED, error);
        return;
    }
    Report(SERVICE_RUNNING);
    const HANDLE watch[]{active->stop.get(), process.get()};
    switch (WaitForMultipleObjects(static_cast<DWORD>(std::size(watch)), watch, FALSE, INFINITE)) {
    case WAIT_OBJECT_0:
        Report(SERVICE_STOP_PENDING);
        SetEvent(guest_stop.get());
        if (WaitForSingleObject(process.get(), 5000) != WAIT_OBJECT_0)
            job.reset();
        if (WaitForSingleObject(process.get(), 10000) != WAIT_OBJECT_0)
            Report(SERVICE_STOPPED, ERROR_TIMEOUT);
        else
            Report(SERVICE_STOPPED);
        break;
    case WAIT_OBJECT_0 + 1: {
        DWORD result = 1;
        if (!GetExitCodeProcess(process.get(), &result))
            Report(SERVICE_STOPPED, GetLastError());
        else
            Report(SERVICE_STOPPED, result ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR, result);
        break;
    }
    default:
        Report(SERVICE_STOPPED, GetLastError());
        break;
    }
}

} // namespace

void AddServiceCommands(CLI::App& root) {
    auto& services = *root.add_subcommand("service", "Manage Windows background services");
    services.require_subcommand(1, 1);

    struct AddOptions { std::string file; std::string name; bool manual = false; };
    const auto input = std::make_shared<AddOptions>();
    auto& add = *services.add_subcommand("add", "Register a trusted executable as a Windows service");
    add.add_option("file", input->file, "Service executable")->required();
    add.add_option("--name", input->name, "Name (defaults to the executable stem)");
    add.add_flag("--manual", input->manual, "Start on demand instead of at boot");
    add.callback([input] { Register(input->file, input->name, input->manual); });

    services.add_subcommand("list", "List WinAnd services")->callback(List);
    for (const std::string action : {"start", "stop", "restart", "status", "remove"}) {
        auto& command = *services.add_subcommand(action, action + " a WinAnd service");
        const auto name = std::make_shared<std::string>();
        command.add_option("name", *name, "WinAnd service name")->required();
        command.callback([name, action] {
            const auto full = ServiceName(*name);
            DWORD access = SERVICE_QUERY_STATUS;
            if (action == "start" || action == "restart")
                access |= SERVICE_START;
            if (action == "stop" || action == "restart" || action == "remove")
                access |= SERVICE_STOP;
            if (action == "remove")
                access |= DELETE;
            const auto service = Open(full, access);
            if (action == "stop" || action == "restart" || action == "remove")
                Stop(service.get());
            if (action == "start" || action == "restart")
                Start(service.get());
            if (action == "remove" && !DeleteService(service.get()) && GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE)
                Failed("Cannot remove the service");
            if (JsonMode()) {
                Value::Object info{{L"name", Value{full.substr(prefix.size())}}};
                if (action != "remove") {
                    const auto status = Status(service.get());
                    info.emplace(L"state", Value{utf16(State(status.dwCurrentState))});
                    info.emplace(L"win32_exit_code", Value{static_cast<double>(status.dwWin32ExitCode)});
                    info.emplace(L"guest_exit_code", Value{static_cast<double>(status.dwServiceSpecificExitCode)});
                }
                SetResult(std::move(info));
            } else if (action == "status") {
                const auto status = Status(service.get());
                std::cout << State(status.dwCurrentState) << "\twin32=" << status.dwWin32ExitCode
                          << "\tguest=" << status.dwServiceSpecificExitCode << '\n';
            }
        });
    }

    auto& host = *root.add_subcommand("service-host");
    host.group("");
    struct HostOptions { std::string name; std::string file; };
    const auto options = std::make_shared<HostOptions>();
    host.add_option("name", options->name)->required();
    host.add_option("file", options->file)->required();
    host.callback([options] {
        ServiceHost service{nullptr, {}, ServiceName(options->name), fs::path(utf16(options->file))};
        active = &service;
        SERVICE_TABLE_ENTRYW dispatch[]{{service.name.data(), ServiceMain}, {nullptr, nullptr}};
        const auto ok = StartServiceCtrlDispatcherW(dispatch);
        const auto error = GetLastError();
        active = nullptr;
        if (!ok)
            Failed("Cannot connect to the Service Control Manager", error);
    });
}

} // namespace winand::cli

