#include "app_build.h"
#include "app_install.h"
#include "app_run.h"
#include "cli/output.h"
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

fs::path BundledStub(const fs::path& host) {
    const auto base = host.parent_path() / L"winand_stub.exe";
    if (!fs::is_regular_file(base))
        throw std::runtime_error("Cannot find winand_stub.exe next to winand.exe");
    return base;
}

void BuildOrInstall(const BuildOptions& options, bool install) {
    if (!options.output.empty() && !options.directory.empty())
        throw std::runtime_error("Choose either an exact output path or an output directory");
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

} // namespace

} // namespace winand::cli

namespace winand::commands {
namespace fs = std::filesystem;
using namespace winand::cli;
namespace {
std::string Utf8Path(const fs::path& path) {
    return encode_text(path.wstring(), Encoding::Utf8);
}
winand::cli::AppSelector Selector(const std::string& target, bool user, bool system) {
    if (user && system)
        throw std::runtime_error("--user and --system cannot be used together");
    return {target, user, system};
}
}

int AppBuild(const fs::path& file, const std::vector<fs::path>& packages,
             const fs::path& output, const fs::path& directory, bool no_scan) {
    BuildOptions options;
    options.file = Utf8Path(file);
    for (const auto& package : packages) options.splits.push_back(Utf8Path(package));
    options.output = output.empty() ? "" : Utf8Path(output);
    options.directory = directory.empty() ? "" : Utf8Path(directory);
    options.no_scan = no_scan;
    BuildOrInstall(options, false);
    return 0;
}

int AppInstall(const fs::path& file, const std::vector<fs::path>& packages,
               const fs::path& output, const fs::path& directory, bool no_scan, bool system) {
    BuildOptions options;
    options.file = Utf8Path(file);
    for (const auto& package : packages) options.splits.push_back(Utf8Path(package));
    options.output = output.empty() ? "" : Utf8Path(output);
    options.directory = directory.empty() ? "" : Utf8Path(directory);
    options.no_scan = no_scan;
    options.system = system;
    BuildOrInstall(options, true);
    return 0;
}

int AppRun(const fs::path& file, const std::vector<fs::path>& packages,
           const fs::path& runtime_folder, const std::string& runtime,
           const std::vector<std::string>& arguments) {
    if (!runtime_folder.empty() && !runtime.empty())
        throw std::runtime_error("--winandsys and --runtime cannot be used together");
    PackageOptions options;
    options.file = Utf8Path(file);
    for (const auto& package : packages) options.splits.push_back(Utf8Path(package));
    const auto host = stub::CommandLine::ParseCurrentProcess().exe_path;
    const int status = RunApp(host, PackagePaths(options), runtime_folder,
                              utf16(runtime), arguments);
    if (JsonMode()) SetResult({{L"exit_code", Value{static_cast<double>(status)}}});
    return status;
}

int AppList() { ListApps(); return 0; }

int AppInspect(const std::string& target, bool user, bool system) {
    Inspect(Selector(target, user, system)); return 0;
}

int AppUninstall(const std::string& target, bool user, bool system) {
    const auto installed = RequireApp(Selector(target, user, system));
    UninstallApp(installed, stub::CommandLine::ParseCurrentProcess().exe_path);
    if (JsonMode()) SetResult({{L"id", Value{installed.id}}});
    return 0;
}

int AppClear(const std::string& target, bool user, bool system, bool cache) {
    const auto installed = RequireApp(Selector(target, user, system));
    ClearAppData(installed, cache);
    if (JsonMode())
        SetResult({{L"id", Value{installed.id}},
                   {L"cleared", Value{std::wstring(cache ? L"cache" : L"storage")}}});
    return 0;
}

int AppUpdate(const std::string& target, bool user, bool system) {
    const auto selected = Selector(target, user, system);
    const auto path = utf16(selected.target);
    const auto installed = FindInstalledApp(path, selected.scope());
    if (installed && installed->system) RequireElevation();
    const auto executable = installed ? installed->executable : fs::absolute(fs::path(path));
    const auto base = BundledStub(stub::CommandLine::ParseCurrentProcess().exe_path);
    bool signed_before = false;
    {
        const PackageFile original(executable);
        signed_before = has_pe_certificate(original.bytes());
    }
    UpdateApp(base, executable);
    if (signed_before)
        std::cerr << "The updated executable is unsigned and must be signed again if a signature is required.\n";
    if (JsonMode())
        SetResult({{L"output", Value{executable.wstring()}},
                   {L"previous_certificate_present", Value{signed_before}}});
    else
        std::cout << encode_text(executable.wstring(), Encoding::Utf8) << '\n';
    return 0;
}
} // namespace winand::commands
