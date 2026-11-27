#include "app_install.h"

#include "json.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {

namespace fs = std::filesystem;
constexpr std::wstring_view classes = L"Software\\Classes\\";
constexpr wchar_t uninstall_root[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
constexpr std::wstring_view prefix = L"WinAnd.App.";

HKEY Hive(bool system) {
    return system ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

std::wstring UninstallKey(std::wstring_view id) {
    return std::wstring(uninstall_root) + L'\\' + std::wstring(id);
}

struct CloseKey {
    void operator()(HKEY key) const { RegCloseKey(key); }
};
using RegistryKey = std::unique_ptr<std::remove_pointer_t<HKEY>, CloseKey>;

void SetRegistryValue(HKEY hive, const std::wstring& key, PCWSTR name, DWORD type,
                      const void* data, DWORD bytes) {
    HKEY raw = nullptr;
    const auto opened = RegCreateKeyExW(hive, key.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                                       KEY_SET_VALUE, nullptr, &raw, nullptr);
    if (opened != ERROR_SUCCESS)
        throw std::runtime_error("Cannot create Windows app registration (error " + std::to_string(opened) + ")");
    const RegistryKey handle(raw);
    const auto saved = RegSetValueExW(handle.get(), name, 0, type, static_cast<const BYTE*>(data), bytes);
    if (saved != ERROR_SUCCESS)
        throw std::runtime_error("Cannot write Windows app registration (error " + std::to_string(saved) + ")");
}

void SetString(HKEY hive, const std::wstring& key, PCWSTR name, const std::wstring& value) {
    SetRegistryValue(hive, key, name, REG_SZ, value.c_str(),
                     static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

std::wstring ReadString(HKEY hive, const std::wstring& key, PCWSTR name) {
    DWORD size = 0;
    if (RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS)
        return {};
    if (size < sizeof(wchar_t) || size > 128 * 1024 || size % sizeof(wchar_t))
        return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS)
        return {};
    value.resize(size / sizeof(wchar_t) - 1);
    return value.find(L'\0') == value.npos ? value : std::wstring{};
}

fs::path KnownFolder(const KNOWNFOLDERID& id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw)))
        throw std::runtime_error("Cannot find the Windows app directory");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    return path.get();
}

std::wstring AppId(const fs::path& exe) {
    // Keep the existing ProgID hash so upgrades can remove earlier associations.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto character : exe.native()) {
        hash ^= character;
        hash *= 1099511628211ULL;
    }
    return std::wstring(prefix) + std::to_wstring(hash);
}

bool Equal(std::wstring_view left, std::wstring_view right) {
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool ValidExtension(std::wstring_view extension) {
    return extension.size() > 1 && extension.size() <= 32 && extension.front() == L'.' &&
        extension.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-+", 1) == extension.npos;
}

std::wstring Quote(const fs::path& path) {
    return L'"' + path.wstring() + L'"';
}

fs::path ShortcutPath(const InstalledApp& app) {
    auto name = app.name.substr(0, 110);
    for (auto& character : name) {
        if (character < 32 || std::wstring_view(L"<>:\"/\\|?*").find(character) != std::wstring_view::npos)
            character = L'_';
    }
    return KnownFolder(app.system ? FOLDERID_CommonPrograms : FOLDERID_Programs) /
        L"WinAnd" / (name + L" (" + app.id.substr(prefix.size()) + L").lnk");
}

void CreateShortcut(const InstalledApp& app) {
    const auto shortcut = ShortcutPath(app);
    fs::create_directories(shortcut.parent_path());
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized))
        throw std::runtime_error("Cannot initialize Windows shortcut support");
    const auto status = [&] {
        using Microsoft::WRL::ComPtr;
        ComPtr<IShellLinkW> link;
        auto hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()));
        if (FAILED(hr)) return hr;
        hr = link->SetPath(app.executable.c_str());
        if (FAILED(hr)) return hr;
        hr = link->SetWorkingDirectory(app.executable.parent_path().c_str());
        if (FAILED(hr)) return hr;
        hr = link->SetDescription(app.name.c_str());
        if (FAILED(hr)) return hr;
        ComPtr<IPersistFile> file;
        hr = link.As(&file);
        return FAILED(hr) ? hr : file->Save(shortcut.c_str(), TRUE);
    }();
    CoUninitialize();
    if (FAILED(status))
        throw std::runtime_error("Cannot create the Start menu shortcut");
}

void DeleteRegistryTree(HKEY hive, const std::wstring& key) {
    const auto status = RegDeleteTreeW(hive, key.c_str());
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND)
        throw std::runtime_error("Cannot remove Windows app registration");
}

void RemoveAssociations(const InstalledApp& app) {
    const auto hive = Hive(app.system);
    for (const auto& ext : app.extensions) {
        const auto key = std::wstring(classes) + ext + L"\\OpenWithProgids";
        const auto status = RegDeleteKeyValueW(hive, key.c_str(), app.id.c_str());
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND)
            throw std::runtime_error("Cannot remove a Windows file association");
    }
    DeleteRegistryTree(hive, std::wstring(classes) + app.id);
}

void AddAssociations(const InstalledApp& app) {
    if (app.extensions.empty())
        return;
    const auto hive = Hive(app.system);
    const auto key = std::wstring(classes) + app.id;
    const auto exe = Quote(app.executable);
    SetString(hive, key, nullptr, app.name);
    SetString(hive, key + L"\\DefaultIcon", nullptr, exe + L",0");
    SetString(hive, key + L"\\shell\\open\\command", nullptr, exe + L" \"%1\"");
    for (const auto& extension : app.extensions)
        SetRegistryValue(hive, std::wstring(classes) + extension + L"\\OpenWithProgids",
                         app.id.c_str(), REG_NONE, nullptr, 0);
}

std::optional<InstalledApp> ReadApp(const std::wstring& id, bool system) {
    if (!id.starts_with(prefix) || id.size() <= prefix.size() ||
        id.find_first_not_of(L"0123456789", prefix.size()) != id.npos)
        return {};
    const auto hive = Hive(system);
    const auto key = UninstallKey(id);
    auto executable = fs::path(ReadString(hive, key, L"WinAndExecutable"));
    if (!executable.is_absolute() || AppId(executable) != id)
        return {};
    InstalledApp app{id, ReadString(hive, key, L"WinAndPackageId"), ReadString(hive, key, L"DisplayName"),
                     ReadString(hive, key, L"DisplayVersion"), ReadString(hive, key, L"Publisher"),
                     std::move(executable), {}, system};
    const auto extensions = ReadString(hive, key, L"WinAndExtensions");
    size_t start = 0;
    while (start < extensions.size()) {
        const auto end = extensions.find(L';', start);
        const auto extension = extensions.substr(start, end - start);
        if (ValidExtension(extension))
            app.extensions.push_back(extension);
        if (end == extensions.npos)
            break;
        start = end + 1;
    }
    return app;
}

bool ValidPackage(std::wstring_view package) {
    constexpr std::wstring_view letters = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    constexpr std::wstring_view identifier = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    if (package.size() > 255 || package.find(L'.') == package.npos)
        return false;
    for (;;) {
        const auto dot = package.find(L'.');
        const auto component = package.substr(0, dot);
        if (component.empty() || letters.find(component.front()) == letters.npos ||
            component.find_first_not_of(identifier) != component.npos)
            return false;
        if (dot == package.npos)
            return true;
        package.remove_prefix(dot + 1);
    }
}

void VerifyDirectory(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            throw std::runtime_error("Cannot verify the app data directory");
    } else if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        throw std::runtime_error("App data path contains a link or is not a directory");
    }
}

void RemoveDataTree(const fs::path& target) {
    // Windows reparse points can redirect deletion. Standard paths and their children must be local.
    VerifyDirectory(target);
    if (!fs::exists(target))
        return;
    for (const auto& child : fs::recursive_directory_iterator(target)) {
        const auto attributes = GetFileAttributesW(child.path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            throw std::runtime_error("App data contains a link or an inaccessible file");
    }
    fs::remove_all(target);
}

} // namespace

fs::path InstallDirectory(bool system) {
    return KnownFolder(system ? FOLDERID_ProgramFiles : FOLDERID_LocalAppData) / L"WinAnd" / L"Apps";
}

namespace {

bool Elevated() {
    TOKEN_ELEVATION elevation{};
    DWORD length = 0;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        throw std::runtime_error("Cannot check administrator privileges");
    const auto ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length);
    CloseHandle(token);
    if (!ok)
        throw std::runtime_error("Cannot check administrator privileges");
    return elevation.TokenIsElevated != 0;
}

void RelaunchUninstall(const InstalledApp& app, const fs::path& tool) {
    const auto arguments = L"app uninstall " + app.id + L" --system";
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS;
    launch.lpVerb = L"runas";
    launch.lpFile = tool.c_str();
    launch.lpParameters = arguments.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&launch) || !launch.hProcess)
        throw std::runtime_error("System-wide uninstall requires administrator approval");
    DWORD status = 1;
    const bool ok = WaitForSingleObject(launch.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                    GetExitCodeProcess(launch.hProcess, &status);
    CloseHandle(launch.hProcess);
    if (!ok || status)
        throw std::runtime_error("The elevated uninstaller did not complete");
}

} // namespace

void RequireElevation() {
    if (!Elevated())
        throw std::runtime_error("Run WinAnd as administrator to use --system");
}

void RegisterInstalledApp(const fs::path& cli, const fs::path& exe, const AppMetadata& metadata, bool system) {
    InstalledApp app{AppId(exe), metadata.package_id, metadata.product_name, metadata.version,
                     metadata.company_name, exe, metadata.extensions, system};
    if (app.name.empty())
        app.name = exe.stem().wstring();
    const auto previous = ReadApp(app.id, system);
    const auto hive = Hive(system);
    const auto key = UninstallKey(app.id);
    const auto command = Quote(cli) + L" app uninstall " + app.id + (system ? L" --system" : L" --user");

    std::wstring extensions;
    for (const auto& extension : app.extensions)
        extensions += extension + L';';
    try {
        CreateShortcut(app);
        if (previous)
            RemoveAssociations(*previous);
        AddAssociations(app);
        SetString(hive, key, L"WinAndExecutable", exe.wstring());
        SetString(hive, key, L"WinAndPackageId", app.package);
        SetString(hive, key, L"WinAndExtensions", extensions);
        SetString(hive, key, L"DisplayVersion", app.version);
        SetString(hive, key, L"Publisher", app.publisher);
        SetString(hive, key, L"InstallLocation", exe.parent_path().wstring());
        SetString(hive, key, L"DisplayIcon", Quote(exe) + L",0");
        SetString(hive, key, L"UninstallString", command);
        SetString(hive, key, L"QuietUninstallString", command);
        const DWORD disabled = 1;
        SetRegistryValue(hive, key, L"NoModify", REG_DWORD, &disabled, sizeof(disabled));
        SetRegistryValue(hive, key, L"NoRepair", REG_DWORD, &disabled, sizeof(disabled));
        SetString(hive, key, L"DisplayName", app.name);
    } catch (...) {
        if (!previous) {
            try {
                fs::remove(ShortcutPath(app));
                RemoveAssociations(app);
                DeleteRegistryTree(hive, key);
            } catch (...) {
                // Retain the error that caused registration to fail.
            }
        }
        throw;
    }
    if (previous && ShortcutPath(*previous) != ShortcutPath(app))
        fs::remove(ShortcutPath(*previous));
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

std::vector<InstalledApp> InstalledApps() {
    std::vector<InstalledApp> apps;
    for (const bool system : {false, true}) {
        HKEY raw = nullptr;
        const auto status = RegOpenKeyExW(Hive(system), uninstall_root, 0, KEY_ENUMERATE_SUB_KEYS, &raw);
        if (status == ERROR_FILE_NOT_FOUND)
            continue;
        if (status != ERROR_SUCCESS)
            throw std::runtime_error("Cannot read Windows app registrations");
        const RegistryKey key(raw);
        for (DWORD index = 0;; ++index) {
            wchar_t name[256]{};
            DWORD size = static_cast<DWORD>(std::size(name));
            const auto result = RegEnumKeyExW(key.get(), index, name, &size, nullptr, nullptr, nullptr, nullptr);
            if (result == ERROR_NO_MORE_ITEMS)
                break;
            if (result == ERROR_MORE_DATA)
                continue;
            if (result != ERROR_SUCCESS)
                throw std::runtime_error("Cannot list Windows app registrations");
            if (auto app = ReadApp(std::wstring(name, size), system))
                apps.push_back(std::move(*app));
        }
    }
    return apps;
}

std::optional<InstalledApp> FindInstalledApp(std::wstring_view selector, std::optional<bool> system) {
    if (selector.empty())
        return {};
    std::optional<InstalledApp> match;
    const fs::path selection(selector);
    std::error_code error;
    const auto absolute = fs::absolute(selection, error).lexically_normal();
    for (auto& app : InstalledApps()) {
        if ((system && *system != app.system) ||
            (!Equal(selector, app.id) && !Equal(selector, app.package) && !Equal(selector, app.name) &&
             (error || !Equal(absolute.native(), app.executable.native()))))
            continue;
        if (match)
            throw std::runtime_error("Multiple installations match. Use the full EXE path or choose --user/--system.");
        match = std::move(app);
    }
    return match;
}

void UninstallApp(const InstalledApp& app, const fs::path& tool) {
    if (app.system && !Elevated()) {
        RelaunchUninstall(app, tool);
        return;
    }
    if (fs::exists(app.executable)) {
        if (!IsWinAndApp(app.executable))
            throw std::runtime_error("The installed path no longer contains a WinAnd app");
        fs::remove(app.executable);
    }
    fs::remove(ShortcutPath(app));
    RemoveAssociations(app);
    DeleteRegistryTree(Hive(app.system), UninstallKey(app.id));
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void ClearAppData(const InstalledApp& app, bool cache_only) {
    if (!ValidPackage(app.package))
        throw std::runtime_error("The app has no recognized Android package ID");
    auto root = KnownFolder(FOLDERID_LocalAppData);
    VerifyDirectory(root);
    root /= L"WinAnd";
    VerifyDirectory(root);
    root /= L"data";
    VerifyDirectory(root);
    const auto package = root / app.package;
    VerifyDirectory(package);
    if (!cache_only) {
        RemoveDataTree(package);
        return;
    }
    RemoveDataTree(package / L"cache");
    RemoveDataTree(package / L"code_cache");
}

} // namespace winand::cli
