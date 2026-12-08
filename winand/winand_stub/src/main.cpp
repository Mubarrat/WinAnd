#include <crtdbg.h>
#include <stdlib.h>
#include <algorithm>
#include <string>
#include <string_view>
#include "stub/app_info.h"
#include "stub/args.h"
#include "stub/locator.h"
#include "stub/runtime_command.h"
#include "stub/runtime_host.h"
#include "stub/runtime_prompt.h"

#include "encoding.h"
#include "json.h"

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>

namespace winand::stub {

void ReportError(std::wstring_view message) {
    const auto stream = GetStdHandle(STD_ERROR_HANDLE);
    if (stream && stream != INVALID_HANDLE_VALUE) {
        std::wstring text(message);
        text += L'\n';
        const auto utf8 = encode_text(text, Encoding::Utf8);
        size_t offset = 0;
        while (offset < utf8.size()) {
            DWORD written = 0;
            if (!WriteFile(stream, utf8.data() + offset,
                           static_cast<DWORD>(std::min<size_t>(utf8.size() - offset, MAXDWORD)),
                           &written, nullptr) || !written)
                break;
            offset += written;
        }
        if (offset == utf8.size())
            return;
    }
    const auto debug_text = std::wstring(message) + L"\n";
    OutputDebugStringW(debug_text.c_str());
}

namespace {

bool ConfirmRuntime(const std::filesystem::path& exe, const std::wstring& title,
                    const ConfigPaths& paths, const RuntimeCommand& command,
                    const RuntimeSelection& selection) {
    std::wstring error;
    for (;;) {
        const std::filesystem::path* save_path = nullptr;
        switch (RememberRuntime(exe, title, paths, selection, error)) {
        case RememberAction::Cancel: return false;
        case RememberAction::Once: return true;
        case RememberAction::Default:
            if (command.MarkDefault(selection.folder))
                return true;
            error = L"WinAnd could not mark this runtime as the default.";
            continue;
        case RememberAction::WorkingDirectory: save_path = &*paths.working_config; break;
        case RememberAction::ExecutableDirectory: save_path = &paths.executable_config; break;
        }
        if (SaveRuntime(*save_path, selection.folder))
            return true;
        error = L"Could not save the runtime selection to:\n" + save_path->wstring();
    }
}

int Launch(HINSTANCE instance) {
    const auto cmd = CommandLine::ParseCurrentProcess();
    const auto title = QueryAppTitle(cmd.exe_path);
    const ConfigPaths paths(cmd.exe_path, cmd.config_override);
    const PackageFile executable(cmd.exe_path);
    const auto packages = embedded_packages(executable.bytes());

    auto configured = LocateConfiguredRuntime(cmd, paths);
    if (!configured.error.empty() && (cmd.config_override || !cmd.parse_error.empty())) {
        ReportError(configured.error);
        return ERROR_INVALID_DATA;
    }
    if (configured.folder) {
        if (auto host = RuntimeHost::Load(*configured.folder, configured.error, !packages.empty()))
            return host->Launch(instance, cmd, packages);
    }

    const RuntimeCommand command(cmd.exe_path);
    const auto catalog = command.List();
    if (configured.error.empty()) {
        if (catalog.preferred || catalog.folders.size() == 1) {
            const auto& folder = catalog.folders[catalog.preferred.value_or(0)];
            if (auto host = RuntimeHost::Load(folder, configured.error, !packages.empty()))
                return host->Launch(instance, cmd, packages);
        } else if (catalog.folders.empty()) {
            configured.error = L"No registered WinAndSys runtime was found. "
                L"Browse to an installed folder or register one with 'winand runtime add <folder>'.";
        } else {
            configured.error = L"Multiple WinAndSys runtimes are registered. Choose one for this app.";
        }
    }

    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    for (;;) {
        const auto selection = ChooseRuntime(cmd.exe_path, title, configured.error, paths, catalog);
        if (!selection)
            return 1;
        auto host = RuntimeHost::Load(selection->folder, configured.error, !packages.empty());
        if (!host)
            continue;
        if (ConfirmRuntime(cmd.exe_path, title, paths, command, *selection))
            return host->Launch(instance, cmd, packages);
    }
}

} // namespace
} // namespace winand::stub

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int result = 1;
    try {
        result = winand::stub::Launch(instance);
    } catch (const std::exception& error) {
        const auto message = winand::decode_text(error.what());
        winand::stub::ReportError(message);
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return result;
}
