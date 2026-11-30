#include "app_commands.h"

#include "app_build.h"
#include "app_install.h"
#include "app_run.h"
#include "cli_output.h"
#include "encoding.h"
#include "json.h"
#include "package_archive.h"
#include "package_file.h"

#include <windows.h>
#include <shlobj.h>
#include "stub/args.h"

#include <iostream>
#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {

namespace fs = std::filesystem;

struct PackageOptions {
    std::string file;
    std::vector<std::string> splits;
};

struct BuildOptions : PackageOptions {
    std::string output;
    std::string directory;
    bool system = false;
    bool no_scan = false;
};

struct RunOptions : PackageOptions {
    std::string runtime;
    std::string folder;
};

std::vector<fs::path> PackagePaths(const PackageOptions& options) {
    auto inputs = options.splits;
    inputs.insert(inputs.begin(), options.file);
    std::vector<fs::path> paths;
    for (const auto& input : inputs) {
        const auto path = fs::absolute(fs::path(utf16(input)));
        if (!fs::is_regular_file(path))
            throw std::runtime_error("Package is not a regular file: " + input);
        paths.push_back(path);
    }
    return paths;
}

void AddPackageOptions(CLI::App& command, PackageOptions& options) {
    command.add_option("file", options.file, "Primary package file")->required();
    command.add_option("--package", options.splits, "Additional split package file (repeatable)")
        ->expected(1)->allow_extra_args(false)->take_all();
}

void AddBuildOptions(CLI::App& command, BuildOptions& options) {
    AddPackageOptions(command, options);
    command.add_flag("--no-scan", options.no_scan,
                     "Skip ZIP bomb thresholds for trusted packages; still check free disk space");
    auto* output = command.add_option("-o,--o,--out,--output", options.output, "Exact output executable path");
    command.add_option("-d,--dir,--o-dir,--out-dir,--output-dir", options.directory,
                       "Output directory")->excludes(output);
}

fs::path BundledStub(const fs::path& host) {
    const auto base = host.parent_path() / L"winand_stub.exe";
    if (!fs::is_regular_file(base))
        throw std::runtime_error("Cannot find winand_stub.exe next to winand.exe");
    return base;
}

void BuildOrInstall(const BuildOptions& options, bool install) {
    if (install && options.system && !IsUserAnAdmin())
        throw std::runtime_error("Run WinAnd as administrator to use --system");
    const auto packages = PackagePaths(options);
    const auto app_name = packages.front().stem().wstring() + L".exe";
    const auto host = stub::CommandLine::ParseCurrentProcess().exe_path;
    const auto base = BundledStub(host);

    const auto directory = options.directory.empty()
        ? fs::path{}
        : fs::absolute(fs::path(utf16(options.directory)));
    auto output = options.output.empty()
        ? (directory.empty() ? fs::current_path() : directory) / app_name
        : fs::absolute(fs::path(utf16(options.output)));
    const auto scan = options.no_scan ? ExpansionScan::Disabled : ExpansionScan::Enabled;
    if (scan == ExpansionScan::Enabled)
        CheckPackageExpansion(packages);
    const auto metadata = ReadAppMetadata(packages);
    if (install) {
        if (options.output.empty()) {
            const auto& id = metadata.package_id;
            const bool valid_id = id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")
                    == id.npos && !id.empty() && id.front() != L'.' && id.back() != L'.';
            const auto destination = directory.empty() ? InstallDirectory(options.system) : directory;
            output = destination / (valid_id ? id + L".exe" : app_name);
        }
        output = output.lexically_normal();
        if (CompareStringOrdinal(output.extension().c_str(), -1, L".exe", -1, TRUE) != CSTR_EQUAL)
            throw std::runtime_error("The installation output must have an .exe extension");
        fs::create_directories(output.parent_path());
        output = fs::weakly_canonical(output);
        if (FindInstalledApp(output.wstring(), !options.system))
            throw std::runtime_error("The executable is already installed under the other scope");
        if (const auto previous = FindInstalledApp(output.wstring(), options.system)) {
            if (previous->package != metadata.package_id)
                throw std::runtime_error("A different app is already installed at this path");
            output = previous->executable;
        }
        if (fs::exists(output) && !IsWinAndApp(output))
            throw std::runtime_error("The installation would replace an unrelated executable");
    } else if (!directory.empty()) {
        fs::create_directories(directory);
    }
    const bool exists = install && fs::exists(output);
    BuildApp(base, output, packages, metadata, scan);
    if (install) {
        try {
            RegisterInstalledApp(host, output, metadata, options.system);
        } catch (...) {
            if (!exists) {
                std::error_code error;
                fs::remove(output, error);
            }
            throw;
        }
    }
    if (JsonMode())
        SetResult({{L"output", Value{output.wstring()}}, {L"package", Value{metadata.package_id}}});
    else
        std::cout << encode_text(output.wstring(), Encoding::Utf8) << '\n';
}

struct AppSelector {
    std::string target;
    bool user = false;
    bool system = false;

    std::optional<bool> scope() const;
};

std::optional<bool> AppSelector::scope() const {
    if (system) return true;
    if (user) return false;
    return std::nullopt;
}

void AddSelector(CLI::App& command, AppSelector& selector) {
    command.add_option("target", selector.target, "Installed app ID, package name, or executable path")->required();
    auto* user = command.add_flag("--user", selector.user, "Use the per-user installation");
    command.add_flag("--system", selector.system, "Use the system-wide installation")->excludes(user);
}

void PrintDocument(Value::Object document) {
    if (JsonMode())
        SetResult(std::move(document));
    else
        std::cout << encode_text(Value{std::move(document)}.serialize(), Encoding::Utf8);
}

Value::Object AppRecord(const InstalledApp& app) {
    return {
        {L"id", Value{app.id}},
        {L"package", Value{app.package}},
        {L"name", Value{app.name}},
        {L"version", Value{app.version}},
        {L"publisher", Value{app.publisher}},
        {L"executable", Value{app.executable.wstring()}},
        {L"system", Value{app.system}}
    };
}

void ListApps() {
    const auto apps = InstalledApps();
    if (JsonMode()) {
        Value::Array records;
        for (const auto& app : apps)
            records.push_back(Value{AppRecord(app)});
        SetResult({{L"apps", Value{std::move(records)}}});
        return;
    }
    if (apps.empty())
        std::cout << "No installed WinAnd apps.\n";
    for (const auto& app : apps) {
        const auto line = app.id + L"  " + app.name + L"  " + app.version +
            (app.system ? L"  [system]  " : L"  [user]  ") + app.executable.wstring();
        std::cout << encode_text(line, Encoding::Utf8) << '\n';
    }
}

void Inspect(const AppSelector& selector) {
    const auto input = utf16(selector.target);
    const auto installed = FindInstalledApp(input, selector.scope());
    const auto file = installed ? installed->executable : fs::absolute(fs::path(input));
    auto document = installed ? AppRecord(*installed) : Value::Object{};
    if (!fs::is_regular_file(file)) {
        if (!installed)
            throw std::runtime_error("App or file not found");
        document.emplace(L"missing", Value{true});
        PrintDocument(std::move(document));
        return;
    }

    const PackageFile data(file);
    Value::Array files;
    if (IsWinAndApp(file)) {
        const auto packages = embedded_packages(data.bytes());
        for (const auto& package : packages)
            files.push_back(Value{Value::Object{
                {L"name", Value{package.name}},
                {L"bytes", Value{std::to_wstring(package.bytes.size())}}
            }});
        document.emplace(L"format", Value{std::wstring(L"WinAnd V1")});
        if (!installed) {
            const auto metadata = ReadEmbeddedAppMetadata(packages);
            document.emplace(L"name", Value{metadata.product_name});
            document.emplace(L"package", Value{metadata.package_id});
            document.emplace(L"publisher", Value{metadata.company_name});
            document.emplace(L"version", Value{metadata.version});
            document.emplace(L"launcher_activity", Value{metadata.launcher_activity});
        }
    } else {
        if (installed || CompareStringOrdinal(file.extension().c_str(), -1, L".exe", -1, TRUE) == CSTR_EQUAL)
            throw std::runtime_error("The EXE was not built with winand_stub");
        const auto metadata = ReadAppMetadata(std::span(&file, 1));
        document.emplace(L"name", Value{metadata.product_name});
        document.emplace(L"package", Value{metadata.package_id});
        document.emplace(L"publisher", Value{metadata.company_name});
        document.emplace(L"version", Value{metadata.version});
        document.emplace(L"launcher_activity", Value{metadata.launcher_activity});
        files.push_back(Value{Value::Object{
            {L"name", Value{file.filename().wstring()}},
            {L"bytes", Value{std::to_wstring(data.bytes().size())}}
        }});
    }
    document.emplace(L"path", Value{file.wstring()});
    document.emplace(L"files", Value{std::move(files)});
    PrintDocument(std::move(document));
}

InstalledApp RequireApp(const AppSelector& selector) {
    auto app = FindInstalledApp(utf16(selector.target), selector.scope());
    if (!app)
        throw std::runtime_error("Installed WinAnd app not found; use 'winand app list'");
    return std::move(*app);
}

void AddInspect(CLI::App& parent, bool shortcut = false) {
    auto& inspect = *parent.add_subcommand("inspect", "Inspect an installed app, packaged EXE, or package file");
    if (shortcut)
        inspect.group("Quick Aliases");
    const auto selector = std::make_shared<AppSelector>();
    AddSelector(inspect, *selector);
    inspect.callback([selector] { Inspect(*selector); });
}

void AddManagementCommands(CLI::App& app) {
    auto& list = *app.add_subcommand("list", "List installed WinAnd apps");
    list.alias("lists");
    list.callback(ListApps);
    AddInspect(app);

    auto& uninstall = *app.add_subcommand("uninstall", "Remove an installed app and its Windows registrations");
    uninstall.alias("remove");
    const auto uninstall_selector = std::make_shared<AppSelector>();
    AddSelector(uninstall, *uninstall_selector);
    uninstall.callback([uninstall_selector] {
        const auto app = RequireApp(*uninstall_selector);
        UninstallApp(app, stub::CommandLine::ParseCurrentProcess().exe_path);
        if (JsonMode())
            SetResult({{L"id", Value{app.id}}});
    });

    auto& clear = *app.add_subcommand("clear", "Clear Android app storage or cache");
    clear.require_subcommand(1, 1);
    const auto add_clear = [](CLI::App& parent, const char* name, bool cache) {
        auto& command = *parent.add_subcommand(name,
            cache ? "Remove cache and code cache" : "Remove the app's private data for the current user");
        const auto selector = std::make_shared<AppSelector>();
        AddSelector(command, *selector);
        command.callback([selector, cache] {
            const auto installed = RequireApp(*selector);
            ClearAppData(installed, cache);
            if (JsonMode())
                SetResult({{L"id", Value{installed.id}}, {L"cleared", Value{std::wstring(cache ? L"cache" : L"storage")}}});
        });
    };
    add_clear(clear, "storage", false);
    add_clear(clear, "cache", true);
    add_clear(app, "clear-data", false);
    add_clear(app, "clear-cache", true);

    auto& update = *app.add_subcommand("update", "Replace an existing WinAnd app's stub");
    const auto selector = std::make_shared<AppSelector>();
    AddSelector(update, *selector);
    update.callback([selector] {
        const auto target = utf16(selector->target);
        const auto installed = FindInstalledApp(target, selector->scope());
        if (installed && installed->system)
            RequireElevation();
        const auto exe = installed ? installed->executable : fs::absolute(fs::path(target));
        const auto base = BundledStub(stub::CommandLine::ParseCurrentProcess().exe_path);
        bool originally_signed = false;
        {
            const PackageFile original(exe);
            originally_signed = has_pe_certificate(original.bytes());
        }
        UpdateApp(base, exe);
        if (originally_signed)
            std::cerr << "The updated executable is unsigned and must be signed again if a signature is required.\n";
        if (JsonMode())
            SetResult({{L"output", Value{exe.wstring()}}, {L"previous_certificate_present", Value{originally_signed}}});
        else
            std::cout << encode_text(exe.wstring(), Encoding::Utf8) << '\n';
    });
}

void AddLaunchCommands(CLI::App& parent, const std::vector<std::string>& forwarded, bool shortcuts) {
    const auto add = [&](const char* name, const char* help) -> CLI::App& {
        auto& command = *parent.add_subcommand(name, help);
        if (shortcuts)
            command.group("Quick Aliases");
        return command;
    };

    auto& build = add("build", "Build a Windows EXE containing the original packages");
    const auto build_options = std::make_shared<BuildOptions>();
    AddBuildOptions(build, *build_options);
    build.callback([build_options] { BuildOrInstall(*build_options, false); });

    auto& install = add("install", "Build and install a packaged app");
    const auto install_options = std::make_shared<BuildOptions>();
    AddBuildOptions(install, *install_options);
    install.add_flag("--system", install_options->system, "Install for all users (requires administrator privileges)");
    install.callback([install_options] { BuildOrInstall(*install_options, true); });

    auto& run = add("run", "Launch package files without building an EXE");
    run.footer("Pass app arguments after a literal --.");
    const auto run_options = std::make_shared<RunOptions>();
    AddPackageOptions(run, *run_options);
    auto* folder = run.add_option("--winandsys", run_options->folder, "WinAndSys runtime folder");
    run.add_option("--runtime", run_options->runtime, "Registered runtime folder name")->excludes(folder);
    run.callback([run_options, forwarded] {
        const auto host = stub::CommandLine::ParseCurrentProcess().exe_path;
        const int status = RunApp(host, PackagePaths(*run_options), fs::path(utf16(run_options->folder)),
                                  utf16(run_options->runtime), forwarded);
        if (JsonMode())
            SetResult({{L"exit_code", Value{static_cast<double>(status)}}});
        if (status)
            throw CLI::RuntimeError("The app exited with a nonzero status", status);
    });
}

} // namespace

void AddAppCommands(CLI::App& root, std::vector<std::string> forwarded) {
    auto& app = *root.add_subcommand("app", "Build, install, or run packaged apps");
    app.require_subcommand(1, 1);
    AddLaunchCommands(app, forwarded, false);
    AddManagementCommands(app);
    AddLaunchCommands(root, forwarded, true);
    AddInspect(root, true);
}

} // namespace winand::cli
