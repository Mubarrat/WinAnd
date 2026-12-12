#include "app_run.h"

#include "app_build.h"
#include "app_config.h"
#include "encoding.h"
#include "cli/cli.h"
#include "internal/runtime_registry.h"
#include "stub/locator.h"
#include "stub/runtime_host.h"

#include <windows.h>

#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>

#include <cstdint>
#include <cstdio>

#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace winand::cli {
namespace {

namespace fs = std::filesystem;
using stub::RuntimeCatalog;
using stub::RuntimeHost;

class GuestOutput {
public:
    explicit GuestOutput(bool redirect) {
        if (!redirect)
            return;
        std::cout.flush();
        std::fflush(stdout);
        saved_ = _dup(_fileno(stdout));
        if (saved_ < 0)
            throw std::runtime_error("Cannot save stdout for JSON output");
        saved_std_output_ = GetStdHandle(STD_OUTPUT_HANDLE);
        int destination = _fileno(stderr);
        if (destination < 0 || _get_osfhandle(destination) == -1) {
            if (_wsopen_s(&sink_, L"NUL", _O_WRONLY | _O_BINARY, _SH_DENYNO, 0) != 0)
                sink_ = -1;
            destination = sink_;
        }
        if (destination < 0 || _dup2(destination, _fileno(stdout)) != 0) {
            Restore();
            throw std::runtime_error("Cannot redirect guest stdout for JSON output");
        }
        // Use the redirected descriptor's own handle for direct Win32 writers.
        const auto destination_handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout)));
        if (destination_handle == INVALID_HANDLE_VALUE ||
            !SetStdHandle(STD_OUTPUT_HANDLE, destination_handle)) {
            Restore();
            throw std::runtime_error("Cannot redirect Win32 guest stdout for JSON output");
        }
        RedirectUniversalCrt(destination_handle);
    }

    ~GuestOutput() {
        if (saved_ < 0)
            return;
        std::cout.flush();
        std::fflush(stdout);
        Restore();
    }

    GuestOutput(const GuestOutput&) = delete;
    GuestOutput& operator=(const GuestOutput&) = delete;

private:
    using CrtDuplicate = int(__cdecl*)(int);
    using CrtDuplicateTo = int(__cdecl*)(int, int);
    using CrtClose = int(__cdecl*)(int);
    using CrtFlushAll = int(__cdecl*)();
    using CrtOpenOsfHandle = int(__cdecl*)(std::intptr_t, int);

    void RedirectUniversalCrt(HANDLE destination) {
        ucrt_ = ::LoadLibraryW(L"ucrtbase.dll");
        if (!ucrt_) {
            Restore();
            throw std::runtime_error("Cannot load the Universal CRT to redirect guest stdout");
        }
        ucrt_dup_ = reinterpret_cast<CrtDuplicate>(::GetProcAddress(ucrt_, "_dup"));
        ucrt_dup2_ = reinterpret_cast<CrtDuplicateTo>(::GetProcAddress(ucrt_, "_dup2"));
        ucrt_close_ = reinterpret_cast<CrtClose>(::GetProcAddress(ucrt_, "_close"));
        ucrt_flush_all_ = reinterpret_cast<CrtFlushAll>(::GetProcAddress(ucrt_, "_flushall"));
        ucrt_open_osfhandle_ = reinterpret_cast<CrtOpenOsfHandle>(
            ::GetProcAddress(ucrt_, "_open_osfhandle"));
        if (!ucrt_dup_ || !ucrt_dup2_ || !ucrt_close_ || !ucrt_flush_all_ ||
            !ucrt_open_osfhandle_) {
            Restore();
            throw std::runtime_error("Universal CRT stdout redirection APIs are unavailable");
        }
        ucrt_saved_ = ucrt_dup_(1);
        HANDLE duplicate = INVALID_HANDLE_VALUE;
        if (!::DuplicateHandle(::GetCurrentProcess(), destination, ::GetCurrentProcess(),
                &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            Restore();
            throw std::runtime_error("Cannot duplicate the guest stdout destination handle");
        }
        const int destination_fd = ucrt_open_osfhandle_(
            reinterpret_cast<std::intptr_t>(duplicate), _O_WRONLY | _O_BINARY);
        if (destination_fd < 0) {
            ::CloseHandle(duplicate);
            Restore();
            throw std::runtime_error("Cannot open the guest stdout destination in the Universal CRT");
        }
        ucrt_redirected_ = ucrt_dup2_(destination_fd, 1) == 0;
        ucrt_close_(destination_fd);
        if (!ucrt_redirected_) {
            Restore();
            throw std::runtime_error("Cannot redirect Universal CRT stdout for JSON output");
        }
    }

    void Restore() {
        if (saved_ < 0 && ucrt_saved_ < 0 && !ucrt_ && sink_ < 0)
            return;
        std::cout.flush();
        std::fflush(stdout);
        if (ucrt_flush_all_)
            (void)ucrt_flush_all_();
        if (ucrt_saved_ >= 0 && ucrt_dup2_ && ucrt_close_) {
            if (ucrt_redirected_)
                (void)ucrt_dup2_(ucrt_saved_, 1);
            (void)ucrt_close_(ucrt_saved_);
            ucrt_saved_ = -1;
        } else if (ucrt_redirected_ && ucrt_dup2_ && ucrt_close_) {
            if (saved_std_output_ != INVALID_HANDLE_VALUE && saved_std_output_ != nullptr) {
                HANDLE duplicate = INVALID_HANDLE_VALUE;
                if (::DuplicateHandle(::GetCurrentProcess(), saved_std_output_,
                        ::GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                    const int source_fd = ucrt_open_osfhandle_(
                        reinterpret_cast<std::intptr_t>(duplicate), _O_WRONLY | _O_BINARY);
                    if (source_fd >= 0) {
                        (void)ucrt_dup2_(source_fd, 1);
                        (void)ucrt_close_(source_fd);
                    } else {
                        ::CloseHandle(duplicate);
                    }
                }
            } else {
                (void)ucrt_close_(1);
            }
        }
        ucrt_redirected_ = false;
        if (saved_ >= 0) {
            (void)_dup2(saved_, _fileno(stdout));
            (void)_close(saved_);
            saved_ = -1;
        }
        if (saved_std_output_ != INVALID_HANDLE_VALUE)
            SetStdHandle(STD_OUTPUT_HANDLE, saved_std_output_);
        if (sink_ >= 0)
            _close(std::exchange(sink_, -1));
        if (ucrt_)
            ::FreeLibrary(std::exchange(ucrt_, nullptr));
    }

    int saved_ = -1;
    int sink_ = -1;
    HANDLE saved_std_output_ = INVALID_HANDLE_VALUE;
    HMODULE ucrt_ = nullptr;
    CrtDuplicate ucrt_dup_ = nullptr;
    CrtDuplicateTo ucrt_dup2_ = nullptr;
    CrtClose ucrt_close_ = nullptr;
    CrtFlushAll ucrt_flush_all_ = nullptr;
    CrtOpenOsfHandle ucrt_open_osfhandle_ = nullptr;
    int ucrt_saved_ = -1;
    bool ucrt_redirected_ = false;
};

void Print(Output& output, std::wstring_view message) {
    const auto text = encode_text(message, Encoding::Utf8);
    if (text.ends_with(": "))
        output.WriteText(text);
    else
        output.Status(text);
}

std::optional<std::wstring> ReadLine() {
    const auto stream = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(stream, &mode)) {
        std::wstring text(32768, L'\0');
        DWORD count = 0;
        if (!ReadConsoleW(stream, text.data(), static_cast<DWORD>(text.size()), &count, nullptr) || !count)
            return std::nullopt;
        text.resize(count);
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n'))
            text.pop_back();
        return text;
    }

    std::string input;
    if (std::getline(std::cin, input))
        return decode_text(input, Encoding::Utf8);
    return std::nullopt;
}

fs::path NamedRuntime(const RuntimeCatalog& catalog, const std::wstring& name) {
    std::optional<fs::path> result;
    for (const auto& folder : catalog.folders) {
        if (CompareStringOrdinal(folder.filename().c_str(), -1, name.c_str(), -1, TRUE) != CSTR_EQUAL)
            continue;
        if (result)
            throw std::runtime_error("Runtime name is ambiguous; use --winandsys with the full folder path");
        result = folder;
    }
    if (!result)
        throw std::runtime_error("Unknown registered runtime name; use 'winand runtime list'");
    return *result;
}

void EditConfig(const fs::path& file, Output& output) {
    if (!stub::CreateAppConfig(file)) {
        Print(output, L"Could not create or open " + file.wstring() + L"\n");
        return;
    }
    const auto argument = L'"' + file.wstring() + L'"';
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"notepad.exe", argument.c_str(),
                                               nullptr, SW_SHOWNORMAL)) <= 32)
        Print(output, L"Edit this file and run the command again: " + file.wstring() + L"\n");
}

bool Remember(const stub::ConfigPaths& paths, const fs::path& folder,
              bool registered, Output& output) {
    for (;;) {
        Print(output, L"\nRemember " + folder.wstring() + L"?\n"
              L"1. Don't remember\n"
              + (paths.explicit_config ? L"2. Save to the selected config file\n"
                                       : L"2. Save in the executable/package directory\n"));
        if (paths.working_config)
            Print(output, L"3. Save in the working directory\n");
        if (registered)
            Print(output, L"4. Mark as default\n");
        Print(output, L"Choice [1], or 0 to go back: ");
        const auto input = ReadLine();
        if (!input || *input == L"0")
            return false;
        if (input->empty() || *input == L"1")
            return true;
        const fs::path* save_to = nullptr;
        if (*input == L"2")
            save_to = &paths.executable_config;
        if (*input == L"3" && paths.working_config)
            save_to = &*paths.working_config;
        if (*input == L"4" && registered) {
            try {
                SetDefaultRuntime(folder);
                return true;
            } catch (const std::runtime_error& error) {
                Print(output, decode_text(error.what()) + L"\n");
            }
        } else if (save_to) {
            if (stub::SaveRuntime(*save_to, folder))
                return true;
            Print(output, L"Could not save " + save_to->wstring() + L"\n");
        }
    }
}

std::optional<RuntimeHost> SelectRuntime(const stub::ConfigPaths& paths,
                                         const RuntimeCatalog& catalog,
                                         std::wstring reason, Output& output) {
    if (!catalog.error.empty())
        Print(output, catalog.error + L"\n");
    const size_t browse = catalog.folders.size() + 1;
    for (;;) {
        Print(output, L"\n" + reason + L"\n");
        for (size_t index = 0; index < catalog.folders.size(); ++index)
            Print(output, std::to_wstring(index + 1) + L". " + catalog.folders[index].wstring() +
                  (catalog.preferred == index ? L" (default)\n" : L"\n"));
        Print(output, std::to_wstring(browse) + L". Enter a WinAndSys runtime folder\n");
        if (paths.working_config)
            Print(output, std::to_wstring(browse + 1) + L". Create or edit " + paths.working_config->wstring() + L"\n");
        const size_t edit_package = browse + (paths.working_config ? 2 : 1);
        Print(output, std::to_wstring(edit_package) + L". Create or edit " + paths.executable_config.wstring() + L"\n");
        Print(output, L"Choice, or 0 to cancel: ");
        const auto input = ReadLine();
        if (!input || input->empty() || *input == L"0")
            return std::nullopt;

        size_t choice = 0;
        for (const auto ch : *input) {
            if (ch < L'0' || ch > L'9' || choice > edit_package) {
                choice = 0;
                break;
            }
            choice = choice * 10 + static_cast<size_t>(ch - L'0');
        }
        if (choice == edit_package || (paths.working_config && choice == browse + 1)) {
            EditConfig(choice == edit_package ? paths.executable_config : *paths.working_config, output);
            return std::nullopt;
        }
        fs::path folder;
        const bool registered = choice > 0 && choice < browse;
        if (registered) {
            folder = catalog.folders[choice - 1];
        } else if (choice == browse) {
            Print(output, L"Runtime folder: ");
            const auto input_folder = ReadLine();
            if (!input_folder)
                return std::nullopt;
            if (input_folder->empty())
                continue;
            std::error_code error;
            folder = fs::absolute(fs::path(*input_folder), error);
            if (error) {
                reason = L"Cannot resolve the supplied runtime folder.";
                continue;
            }
        } else {
            reason = L"Enter one of the listed choices.";
            continue;
        }
        if (auto runtime = RuntimeHost::Load(folder, reason, true)) {
            if (Remember(paths, folder, registered, output))
                return runtime;
        }
    }
}

} // namespace

int RunApp(const fs::path& host, std::span<const fs::path> packages,
           const fs::path& runtime_folder, const std::wstring& runtime_name,
           const fs::path& config_file, std::span<const std::string> args, Output& output) {
    const bool json = output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl;
    const GuestOutput guest_output(json);
    stub::CommandLine command;
    command.exe_path = fs::absolute(packages.front());
    if (!config_file.empty()) command.config_override = config_file;
    if (!config_file.empty()) {
        std::wstring config_error;
        if (!winand::load_app_config(command.exe_path, {}, &config_error, config_file))
            throw std::runtime_error(encode_text(config_error, Encoding::Utf8));
    }
    const stub::ConfigPaths paths(command.exe_path, command.config_override);
    if (!runtime_folder.empty())
        command.winandsys_override = runtime_folder;
    std::optional<RuntimeCatalog> catalog;
    if (!runtime_name.empty()) {
        catalog = RegisteredRuntimes();
        if (!catalog->error.empty())
            throw std::runtime_error(encode_text(catalog->error, Encoding::Utf8));
        command.winandsys_override = NamedRuntime(*catalog, runtime_name);
    }

    auto configured = stub::LocateConfiguredRuntime(command, paths);
    std::optional<RuntimeHost> runtime;
    if (configured.folder)
        runtime = RuntimeHost::Load(*configured.folder, configured.error, true);
    if (!runtime) {
        if (!catalog)
            catalog = RegisteredRuntimes();
        if (configured.error.empty()) {
            if (catalog->preferred || catalog->folders.size() == 1) {
                runtime = RuntimeHost::Load(catalog->folders[catalog->preferred.value_or(0)], configured.error, true);
            } else {
                configured.error = catalog->folders.empty() ? L"No registered WinAndSys runtime was found."
                                                            : L"Multiple WinAndSys runtimes are registered.";
            }
        }
        if (!runtime) {
            if (json) {
                if (!catalog->error.empty())
                    configured.error += L" " + catalog->error;
                throw std::runtime_error(encode_text(configured.error, Encoding::Utf8));
            }
            runtime = SelectRuntime(paths, *catalog, configured.error, output);
        }
    }
    if (!runtime)
        return 1;

    std::vector<std::unique_ptr<PackageFile>> storage;
    std::vector<PackageView> views;
    for (const auto& path : packages) {
        storage.push_back(std::make_unique<PackageFile>(path, true));
        views.push_back({path.filename().wstring(), storage.back()->bytes()});
    }
    const auto metadata = ReadEmbeddedAppMetadata(views);
    const WinAndAppMetadataV1 launch_metadata{
        metadata.package_id.empty() ? nullptr : metadata.package_id.c_str(),
        metadata.launcher_activity.empty() ? nullptr : metadata.launcher_activity.c_str(),
        metadata.application_class.empty() ? nullptr : metadata.application_class.c_str(),
        metadata.application_theme,
        metadata.activity_theme,
        metadata.target_sdk_version};
    command.raw_args.reserve(args.size() + 1);
    command.raw_args.push_back(command.exe_path.wstring());
    for (const auto& argument : args)
        command.raw_args.push_back(utf16(argument));
    for (const auto& argument : command.raw_args)
        command.argv_ptrs.push_back(argument.c_str());
    command.exe_path = host;
    const auto has_launcher = !metadata.package_id.empty() && !metadata.launcher_activity.empty();
    return runtime->Launch(GetModuleHandleW(nullptr), command, views,
                           has_launcher ? &launch_metadata : nullptr);
}

} // namespace winand::cli
