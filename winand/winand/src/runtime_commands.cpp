#include "cli_output.h"
#include "runtime_commands.h"

#include "encoding.h"
#include "json.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {

namespace fs = std::filesystem;

struct Registry {
    std::vector<fs::path> folders;
    std::optional<fs::path> preferred;
};

fs::path RegistryPath() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)))
        throw std::runtime_error("Cannot locate LocalAppData");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> directory(raw, CoTaskMemFree);
    return fs::path(directory.get()) / L"WinAnd" / L"runtimes.json";
}

bool SameFolder(const fs::path& left, const fs::path& right) {
    std::error_code error;
    if (fs::equivalent(left, right, error))
        return true;
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool IsRuntime(const fs::path& folder) {
    std::error_code error;
    return fs::is_regular_file(folder / L"winand_runtime.dll", error);
}

Registry LoadRegistry(const fs::path& file) {
    if (!fs::exists(file))
        return {};
    const auto document = JsonDeserializer::Load(file);
    const auto* entries = document.lookup({L"folders"});
    const auto* folders = entries ? std::get_if<Value::Array>(&entries->data) : nullptr;
    if (!folders)
        throw std::runtime_error("Invalid runtime registry: expected a folders array");

    Registry registry;
    for (const auto& entry : *folders) {
        const auto name = entry.string({});
        if (!name || name->find(L'\0') != name->npos || !fs::path(*name).is_absolute())
            throw std::runtime_error("Invalid runtime registry: expected an absolute folder path");
        registry.folders.emplace_back(*name);
    }
    if (const auto preferred = document.string({L"preferred"}))
        registry.preferred = *preferred;
    return registry;
}

Value RegistryDocument(const Registry& registry) {
    Value::Array folders;
    for (const auto& folder : registry.folders)
        folders.push_back(Value{folder.wstring()});
    Value::Object document;
    document.emplace(L"folders", Value{std::move(folders)});
    if (registry.preferred)
        document.emplace(L"preferred", Value{registry.preferred->wstring()});
    return Value{std::move(document)};
}

class RegistryLock {
public:
    explicit RegistryLock(const fs::path& file) {
        fs::create_directories(file.parent_path());
        auto lock = file;
        lock += L".lock";
        handle_ = CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Cannot lock the runtime registry");
    }

    ~RegistryLock() { CloseHandle(handle_); }

    RegistryLock(const RegistryLock&) = delete;
    RegistryLock& operator=(const RegistryLock&) = delete;

private:
    HANDLE handle_;
};

void SaveRegistry(const fs::path& file, const Registry& registry) {
    auto temporary = file;
    temporary += L".tmp";
    try {
        if (!JsonSerializer::Save(temporary, RegistryDocument(registry)) ||
            !MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("Cannot save the runtime registry");
        }
    } catch (...) {
        std::error_code error;
        fs::remove(temporary, error);
        throw;
    }
}

Registry AvailableRuntimes() {
    auto registry = LoadRegistry(RegistryPath());
    std::erase_if(registry.folders, [](const auto& folder) { return !IsRuntime(folder); });
    if (registry.preferred) {
        const auto entry = std::ranges::find_if(registry.folders, [&](const auto& folder) {
            return SameFolder(folder, *registry.preferred);
        });
        if (entry == registry.folders.end())
            registry.preferred.reset();
        else
            registry.preferred = *entry;
    }

    return registry;
}

void ListRuntimes() {
    const auto registry = AvailableRuntimes();
    if (JsonMode()) {
        SetResult(std::get<Value::Object>(RegistryDocument(registry).data));
    } else if (registry.folders.empty()) {
        std::cout << "No registered WinAndSys runtimes. Use 'winand runtime add <folder>'.\n";
    } else {
        for (const auto& folder : registry.folders) {
            std::cout << encode_text(folder.wstring(), Encoding::Utf8);
            if (registry.preferred && SameFolder(folder, *registry.preferred))
                std::cout << " (default)";
            std::cout << '\n';
        }
    }
}

enum class Action { Add, Remove, Default };

void UpdateRuntime(Action action, const std::string& input) {
    auto folder = fs::weakly_canonical(fs::path(utf16(input)));
    if (!folder.is_absolute())
        folder = fs::absolute(folder).lexically_normal();
    const auto file = RegistryPath();
    const RegistryLock lock(file);
    auto registry = LoadRegistry(file);
    const auto entry = std::ranges::find_if(registry.folders, [&](const auto& registered) {
        return SameFolder(folder, registered);
    });

    switch (action) {
    case Action::Add:
        if (!IsRuntime(folder))
            throw std::runtime_error("The folder must contain winand_runtime.dll");
        if (entry == registry.folders.end())
            registry.folders.push_back(folder);
        break;
    case Action::Remove:
        if (entry == registry.folders.end())
            throw std::runtime_error("WinAndSys folder is not registered");
        if (registry.preferred && SameFolder(*entry, *registry.preferred))
            registry.preferred.reset();
        registry.folders.erase(entry);
        break;
    case Action::Default:
        if (entry == registry.folders.end() || !IsRuntime(*entry))
            throw std::runtime_error("Register a valid WinAndSys folder before making it the default");
        registry.preferred = *entry;
        break;
    }
    SaveRegistry(file, registry);
}

} // namespace

stub::RuntimeCatalog RegisteredRuntimes() {
    try {
        auto registry = AvailableRuntimes();
        stub::RuntimeCatalog catalog;
        if (registry.preferred) {
            const auto preferred = std::ranges::find(registry.folders, *registry.preferred);
            if (preferred != registry.folders.end())
                catalog.preferred = static_cast<size_t>(preferred - registry.folders.begin());
        }
        catalog.folders = std::move(registry.folders);
        return catalog;
    } catch (const std::runtime_error& error) {
        return {{}, {}, decode_text(error.what())};
    }
}

void SetDefaultRuntime(const std::filesystem::path& folder) {
    UpdateRuntime(Action::Default, encode_text(folder.wstring(), Encoding::Utf8));
}

void AddRuntimeCommands(CLI::App& app) {
    auto* runtime = app.add_subcommand("runtime", "Manage registered WinAndSys folders");
    runtime->require_subcommand(1);

    auto* list = runtime->add_subcommand("list", "List registered WinAndSys runtimes");
    list->callback(ListRuntimes);

    const auto add_command = [runtime](const char* name, const char* help, Action action) {
        auto* command = runtime->add_subcommand(name, help);
        auto* folder = command->add_option("folder", "WinAndSys runtime folder")->required();
        command->callback([folder, action] {
            const auto input = folder->as<std::string>();
            UpdateRuntime(action, input);
            if (JsonMode())
                SetResult({{L"folder", Value{utf16(input)}}});
        });
    };
    add_command("add", "Register an existing WinAndSys installation", Action::Add);
    add_command("remove", "Unregister a WinAndSys installation", Action::Remove);
    auto* preferred = runtime->add_subcommand("default", "Set or clear the default WinAndSys runtime");
    auto* folder = preferred->add_option("folder", "Registered WinAndSys runtime folder");
    auto* clear = preferred->add_flag("--clear", "Clear the default runtime preference");
    folder->excludes(clear);
    preferred->callback([folder, clear] {
        if (clear->count()) {
            const auto file = RegistryPath();
            const RegistryLock lock(file);
            auto registry = LoadRegistry(file);
            if (registry.preferred) {
                registry.preferred.reset();
                SaveRegistry(file, registry);
            }
            if (JsonMode()) SetResult({{L"default", Value{}}});
            return;
        }
        if (!folder->count())
            throw CLI::RequiredError("folder or --clear");
        const auto input = folder->as<std::string>();
        UpdateRuntime(Action::Default, input);
        if (JsonMode()) SetResult({{L"folder", Value{utf16(input)}}});
    });
}

} // namespace winand::cli
