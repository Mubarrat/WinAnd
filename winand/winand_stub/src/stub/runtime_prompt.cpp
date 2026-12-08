#include "stub/runtime_prompt.h"

#include "stub/locator.h"
#include "stub/runtime_command.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>
#include <vector>

namespace winand::stub {
namespace {

namespace fs = std::filesystem;

enum ButtonId {
    Browse = 100,
    EditWorking,
    EditExecutable,
    UseOnce,
    SaveWorking,
    SaveExecutable,
    MarkDefault,
    FirstRuntime
};

struct Choice {
    int id;
    std::wstring label;
};

struct CaptionIcons {
    HICON large_icon = nullptr;
    HICON small_icon = nullptr;
};

HRESULT CALLBACK SetCaptionIcons(HWND window, UINT notification, WPARAM, LPARAM, LONG_PTR context) {
    if (notification != TDN_CREATED)
        return S_OK;

    const auto& icons = *reinterpret_cast<const CaptionIcons*>(context);
    if (!icons.small_icon && !icons.large_icon)
        return S_OK;

    // The dialog's modal frame normally suppresses a caption icon.
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_DLGMODALFRAME));
    SetWindowLongPtrW(window, GWL_STYLE, GetWindowLongPtrW(window, GWL_STYLE) | WS_SYSMENU);
    const auto caption_icon = icons.small_icon ? icons.small_icon : icons.large_icon;
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(caption_icon));
    if (icons.large_icon)
        SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icons.large_icon));
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return S_OK;
}

int ShowChoices(const fs::path& exe, const std::wstring& title, const wchar_t* heading, const std::wstring& details,
                const std::vector<Choice>& choices, int preferred = 0) {
    std::vector<TASKDIALOG_BUTTON> buttons;
    buttons.reserve(choices.size());
    for (const auto& choice : choices)
        buttons.push_back({choice.id, choice.label.c_str()});

    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT | TDF_USE_COMMAND_LINKS;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = title.c_str();
    dialog.pszMainIcon = TD_INFORMATION_ICON;
    dialog.pszMainInstruction = heading;
    dialog.pszContent = details.c_str();
    dialog.cButtons = static_cast<UINT>(buttons.size());
    dialog.pButtons = buttons.data();
    dialog.nDefaultButton = preferred;

    CaptionIcons icons;
    ExtractIconExW(exe.c_str(), 0, &icons.large_icon, &icons.small_icon, 1);
    if (!icons.small_icon && !icons.large_icon)
        icons.small_icon = CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
    dialog.pfCallback = SetCaptionIcons;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&icons);

    int clicked = IDCANCEL;
    const HRESULT result = TaskDialogIndirect(&dialog, &clicked, nullptr, nullptr);
    if (icons.large_icon)
        DestroyIcon(icons.large_icon);
    if (icons.small_icon && icons.small_icon != icons.large_icon)
        DestroyIcon(icons.small_icon);
    if (FAILED(result)) {
        MessageBoxW(nullptr, details.c_str(), title.c_str(), MB_ICONINFORMATION | MB_OK);
        return IDCANCEL;
    }
    return clicked;
}

std::optional<fs::path> PickFolder() {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dialog.GetAddressOf()))))
        return std::nullopt;
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM)) ||
        FAILED(dialog->SetTitle(L"Select WinAndSys Runtime Folder")) ||
        FAILED(dialog->Show(nullptr)))
        return std::nullopt;

    Microsoft::WRL::ComPtr<IShellItem> item;
    PWSTR raw = nullptr;
    if (FAILED(dialog->GetResult(item.GetAddressOf())) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
        return std::nullopt;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(raw, CoTaskMemFree);
    return fs::path(folder.get());
}

std::wstring EditLabel(const fs::path& file, const wchar_t* location) {
    std::error_code error;
    const bool exists = fs::exists(file, error);
    return std::wstring(exists ? L"Edit configuration in " : L"Create configuration in ") +
        location + L'\n' + file.wstring();
}

bool OpenConfiguration(const fs::path& file) {
    if (!CreateAppConfig(file))
        return false;

    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", file.c_str(), nullptr,
                                                nullptr, SW_SHOWNORMAL)) > 32)
        return true;
    const auto argument = L'"' + file.wstring() + L'"';
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"notepad.exe",
                                                   argument.c_str(), nullptr, SW_SHOWNORMAL)) > 32;
}

} // namespace

std::optional<RuntimeSelection> ChooseRuntime(const fs::path& exe,
                                               const std::wstring& title, const std::wstring& reason,
                                               const ConfigPaths& paths, const RuntimeCatalog& catalog) {
    std::vector<Choice> choices;
    int preferred = 0;
    for (size_t index = 0; index < catalog.folders.size(); ++index) {
        const int id = FirstRuntime + static_cast<int>(index);
        const bool is_default = catalog.preferred == index;
        if (is_default)
            preferred = id;
        choices.push_back({id, (is_default ? L"Use default WinAndSys runtime\n" : L"Use WinAndSys runtime\n") +
                              catalog.folders[index].wstring()});
    }
    choices.push_back({Browse, L"Select WinAndSys runtime folder\nChoose the folder containing winand_runtime.dll."});
    if (paths.working_config)
        choices.push_back({EditWorking, EditLabel(*paths.working_config, L"the working directory")});
    choices.push_back({EditExecutable, EditLabel(paths.executable_config, L"the executable folder")});

    auto details = reason;
    if (!catalog.error.empty())
        details += L"\n\n" + catalog.error;
    for (;;) {
        const int choice = ShowChoices(exe, title, L"Choose a WinAndSys runtime", details, choices, preferred);
        if (choice == IDCANCEL)
            return std::nullopt;
        if (choice >= FirstRuntime) {
            const auto index = static_cast<size_t>(choice - FirstRuntime);
            if (index < catalog.folders.size())
                return RuntimeSelection{catalog.folders[index], true};
            return std::nullopt;
        }
        if (choice == Browse) {
            if (auto folder = PickFolder())
                return RuntimeSelection{std::move(*folder), false};
            continue;
        }

        const auto& file = choice == EditWorking ? *paths.working_config : paths.executable_config;
        if (OpenConfiguration(file))
            return std::nullopt;
        details = L"Could not create or open the configuration file:\n" + file.wstring();
    }
}

RememberAction RememberRuntime(const fs::path& exe, const std::wstring& title, const ConfigPaths& paths,
                               const RuntimeSelection& selection, const std::wstring& error) {
    std::vector<Choice> choices{{UseOnce, L"Don't remember\nUse this runtime for this launch."}};
    if (paths.working_config) {
        choices.push_back({SaveWorking, L"Save in the working directory\n" +
                                        paths.working_config->wstring()});
    }
    choices.push_back({SaveExecutable,
        (paths.explicit_config ? L"Save to the selected config file\n" : L"Save in the executable folder\n") +
        paths.executable_config.wstring()});
    if (selection.registered)
        choices.push_back({MarkDefault, L"Mark as default\nSet the preferred runtime for this user in WinAnd."});

    auto details = selection.folder.wstring();
    if (!error.empty())
        details += L"\n\n" + error;
    switch (ShowChoices(exe, title, L"Remember this WinAndSys runtime?", details, choices, UseOnce)) {
    case UseOnce: return RememberAction::Once;
    case SaveWorking: return RememberAction::WorkingDirectory;
    case SaveExecutable: return RememberAction::ExecutableDirectory;
    case MarkDefault: return RememberAction::Default;
    default: return RememberAction::Cancel;
    }
}

} // namespace winand::stub
