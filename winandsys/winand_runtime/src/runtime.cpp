#include "framework_session.h"
#include "app_version_resource.h"
#include "winand/desktop_transport.hpp"
#include "winand/runtime_namespace.h"

#include "encoding.h"
#include "package_file.h"

#include <cstdio>
#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <string>
#include <vector>

namespace winand::runtime {

void Report(std::wstring_view error) {
    const auto stream = GetStdHandle(STD_ERROR_HANDLE);
    if (stream && stream != INVALID_HANDLE_VALUE) {
        const auto text = winand::encode_text(std::wstring(error) + L'\n', winand::Encoding::Utf8);
        size_t offset = 0;
        while (offset < text.size()) {
            DWORD written = 0;
            if (!WriteFile(stream, text.data() + offset,
                           static_cast<DWORD>(std::min<size_t>(text.size() - offset, MAXDWORD)),
                           &written, nullptr) || !written)
                break;
            offset += written;
        }
        if (offset == text.size())
            return;
    }
    const auto debug_text = std::wstring(error) + L'\n';
    OutputDebugStringW(debug_text.c_str());
}

} // namespace winand::runtime

using winand::runtime::Report;

namespace {

using winand::framework::Session;

// This ordinary launcher probe runs on the stub's calling thread, before
// the runtime creates an HWND or loads the guest. Do not consume a file/URI
// or service request: this desktop protocol does not deliver Intent payloads.
bool ActivateRunningLauncher(const WinAndGuestV1& guest) {
    if (guest.argc != 0 && !(guest.argc == 1 && guest.argv && guest.argv[0] &&
            ::_wcsicmp(guest.argv[0], guest.host_exe) == 0))
        return false;

    using namespace winand::ipc;
    const std::filesystem::path folder(guest.runtime_folder);
    const auto broker = folder / L"winandsys.exe";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(broker, ec)) return false;

    const auto read = [&](const wchar_t* supplied, const wchar_t* key) {
        if (!supplied || !*supplied)
            return winand::runtime::ReadVersionString(guest.host_exe, key);
        const auto length = ::wcsnlen(supplied, 1025);
        if (length > 1024) throw std::runtime_error("Android launch identity exceeds its size limit");
        return std::wstring(supplied, length);
    };
    const auto* metadata = guest.app_metadata;
    const auto package = read(metadata ? metadata->package_id : nullptr, L"PackageId");
    const auto activity = read(metadata ? metadata->launcher_activity : nullptr, L"LauncherActivity");
    if (package.empty() || package.size() > desktop_transport_text_capacity || activity.empty() ||
        package.find_first_not_of(
            L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._") != package.npos)
        return false;

    auto lease = BrokerLease::Connect(folder, broker);
    DesktopRequestRecord query;
    query.kind = DesktopRequestKind::QueryRunningTask;
    query.text_length = static_cast<std::uint32_t>(package.size());
    std::copy(package.begin(), package.end(), query.text.begin());
    auto& transport = lease.desktop_transport();
    DesktopEventRecord reply;
    if (transport.SendRequest(query, 3000) != DesktopTransportResult::Success ||
        transport.ReceiveEvent(reply, 3000) != DesktopTransportResult::Success ||
        reply.kind != DesktopEventKind::TaskState || reply.status != ERROR_SUCCESS ||
        !reply.task_id || !reply.code || reply.code == ::GetCurrentProcessId())
        return false;

    struct WindowSearch {
        DWORD pid;
        HWND window = nullptr;
    } search{reply.code};
    ::EnumWindows([](HWND candidate, LPARAM context) -> BOOL {
        auto& match = *reinterpret_cast<WindowSearch*>(context);
        DWORD pid = 0;
        ::GetWindowThreadProcessId(candidate, &pid);
        if (pid != match.pid || !::IsWindowVisible(candidate)) return TRUE;
        wchar_t name[64]{};
        if (!::GetClassNameW(candidate, name, ARRAYSIZE(name)) ||
            std::wstring_view(name) != L"WinAnd.NativeHost.V1") return TRUE;
        match.window = candidate;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    if (search.window && ::IsIconic(search.window))
        ::ShowWindowAsync(search.window, SW_RESTORE);
    const bool focused = search.window && ::SetForegroundWindow(search.window);
    Report(L"Pre-boot launcher reused existing WinAnd task " + std::to_wstring(reply.task_id) +
        (focused ? L"; foreground window activated." : L"; foreground window not changed."));
    return true;
}

int Launch(const WinAndGuestV1& guest) {
    if (!guest.runtime_folder || !guest.host_exe)
        return ERROR_INVALID_PARAMETER;
    try {
        if (ActivateRunningLauncher(guest)) return ERROR_SUCCESS;
    } catch (const std::exception& failure) {
        Report(L"Pre-boot launcher query unavailable: " + winand::decode_text(failure.what()));
    }
    const auto bionic_path = std::filesystem::path(guest.runtime_folder) / L"libbionic-win.dll";
    const auto bionic = LoadLibraryExW(bionic_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!bionic) {
        Report(L"Cannot load libbionic-win.dll (Windows error " + std::to_wstring(GetLastError()) + L").");
        return ERROR_MOD_NOT_FOUND;
    }
    struct BionicLifetime {
        HMODULE module;
        ~BionicLifetime() { FreeLibrary(module); }
    } lifetime{bionic};
    Session session;
    std::wstring error;
    const int status = session.RunWindow(guest, error);
    if (!error.empty()) Report(error);
    return status;
}

} // namespace

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchV1(
    HINSTANCE, const wchar_t* host, const wchar_t* folder, std::uint32_t count,
    const WinAndPackageV1* packages, int argc, const wchar_t* const* argv) {
    try {
        return Launch({host, folder, count, packages, argc, argv, nullptr});
    } catch (const std::exception& error) {
        Report(winand::decode_text(error.what()));
        return ERROR_INVALID_DATA;
    }
}

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchPackagesV1(
    HINSTANCE instance, const wchar_t* host, const wchar_t* folder, std::uint32_t count,
    const WinAndPackageV1* packages, int argc, const wchar_t* const* argv) {
    return WinAndLaunchV1(instance, host, folder, count, packages, argc, argv);
}

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchPackagesV2(
    HINSTANCE, const wchar_t* host, const wchar_t* folder, std::uint32_t count,
    const WinAndPackageV1* packages, const WinAndAppMetadataV1* app_metadata,
    int argc, const wchar_t* const* argv) {
    try {
        return Launch({host, folder, count, packages, argc, argv, app_metadata});
    } catch (const std::exception& error) {
        Report(winand::decode_text(error.what()));
        return ERROR_INVALID_DATA;
    }
}

extern "C" __declspec(dllexport) int WINAPI WinAndLaunch(
    HINSTANCE instance, const wchar_t* host, const wchar_t* folder, int argc, const wchar_t* const* argv) {
    try {
        if (!host)
            return ERROR_INVALID_PARAMETER;
        const winand::PackageFile file(host);
        const auto overlay = winand::embedded_packages(file.bytes());
        std::vector<WinAndPackageV1> packages;
        for (const auto& package : overlay)
            packages.push_back({package.name.c_str(), package.bytes.data(), package.bytes.size()});
        if (packages.empty()) {
            Report(L"This executable contains no embedded Android package.");
            return ERROR_INVALID_DATA;
        }
        return WinAndLaunchV1(instance, host, folder, static_cast<std::uint32_t>(packages.size()),
                             packages.data(), argc, argv);
    } catch (const std::exception& error) {
        Report(winand::decode_text(error.what()));
        return ERROR_INVALID_DATA;
    }
}
