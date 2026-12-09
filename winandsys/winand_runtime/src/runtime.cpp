#include "framework_session.h"
#include "startup_window.h"

#include "encoding.h"
#include "package_file.h"

#include <cstdio>
#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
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

int Launch(const WinAndGuestV1& guest) {
    if (!guest.runtime_folder || !guest.host_exe)
        return ERROR_INVALID_PARAMETER;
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
    winand::framework::StartupWindow startup_window;
    auto title = std::filesystem::path(guest.host_exe).stem().wstring();
    if (title.empty()) title = L"Starting Android app";
    startup_window.Start(std::move(title), L"Starting Android runtime");
    Session session;
    std::wstring error;
    if (const auto status = session.Start(guest, error)) {
        Report(error);
        return status;
    }
    const int status = session.RunWindow(guest.host_exe, error, &startup_window);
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
