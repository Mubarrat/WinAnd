#include "cli/cli.h"
#include "internal/runtime_registry.h"

#include "encoding.h"
#include "json.h"
#include "winand/runtime_graphics.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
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

void ListRuntimes(Output& output) {
    const auto registry = AvailableRuntimes();
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl) {
        output.Write(RegistryDocument(registry));
    } else {
        Table table{
            .title = {},
            .columns = {"Name", "Status", "Architecture", "Path", "Default"},
            .rows = {}
        };
        for (const auto& folder : registry.folders) {
            const auto runtime_file = folder / L"winand_runtime.dll";
            std::ifstream stream(runtime_file, std::ios::binary);
            std::array<unsigned char, 64> dos{};
            std::array<unsigned char, 6> signature_and_machine{};
            std::string architecture = "unknown";
            std::uint32_t pe_offset{};
            if (stream.read(reinterpret_cast<char*>(dos.data()), static_cast<std::streamsize>(dos.size())) &&
                dos[0] == 'M' && dos[1] == 'Z') {
                pe_offset = static_cast<std::uint32_t>(dos[0x3c]) |
                    (static_cast<std::uint32_t>(dos[0x3d]) << 8) |
                    (static_cast<std::uint32_t>(dos[0x3e]) << 16) |
                    (static_cast<std::uint32_t>(dos[0x3f]) << 24);
                stream.seekg(pe_offset, std::ios::beg);
                if (stream.read(reinterpret_cast<char*>(signature_and_machine.data()),
                    static_cast<std::streamsize>(signature_and_machine.size())) &&
                    signature_and_machine[0] == 'P' && signature_and_machine[1] == 'E' &&
                    signature_and_machine[2] == 0 && signature_and_machine[3] == 0) {
                    const auto machine = static_cast<std::uint16_t>(signature_and_machine[4]) |
                        (static_cast<std::uint16_t>(signature_and_machine[5]) << 8);
                    if (machine == IMAGE_FILE_MACHINE_AMD64) architecture = "x64";
                    else if (machine == IMAGE_FILE_MACHINE_ARM64) architecture = "ARM64";
                    else if (machine == IMAGE_FILE_MACHINE_I386) architecture = "x86";
                }
            }
            table.rows.push_back({
                encode_text(folder.filename().wstring(), Encoding::Utf8),
                "registered",
                architecture,
                encode_text(folder.wstring(), Encoding::Utf8),
                registry.preferred && SameFolder(folder, *registry.preferred) ? "yes" : "no"
            });
        }
        output.Write(table);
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

} // namespace winand::cli

namespace winand::commands {
using namespace winand::cli;
namespace {
std::string Utf8(const std::filesystem::path& value) {
    return encode_text(value.wstring(), Encoding::Utf8);
}

std::filesystem::path RuntimeRoot(const std::filesystem::path& selected) {
    namespace fs = std::filesystem;
    fs::path bin = selected;
    if (bin.empty()) {
        const auto catalog = RegisteredRuntimes();
        if (catalog.preferred) bin = catalog.folders[*catalog.preferred];
        else if (catalog.folders.size() == 1) bin = catalog.folders.front();
        else throw std::runtime_error(
            "Select a WinAndSys installation with --runtime or set a default runtime");
    }
    if (!fs::is_regular_file(bin / L"winandsys.exe")) bin /= L"bin";
    bin = fs::canonical(bin);
    if (!fs::is_regular_file(bin / L"winandsys.exe"))
        throw std::runtime_error("Selected runtime does not contain winandsys.exe");
    return bin.parent_path();
}
}

int RuntimeListAction(winand::cli::Output& output) { winand::cli::ListRuntimes(output); return 0; }
int RuntimeAddAction(const std::filesystem::path& folder, winand::cli::Output& output) {
    const auto input = Utf8(folder);
    winand::cli::UpdateRuntime(winand::cli::Action::Add, input);
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
        output.Write(Value{Value::Object{{L"folder", Value{utf16(input)}}}});
    return 0;
}
int RuntimeRemoveAction(const std::filesystem::path& folder, winand::cli::Output& output) {
    const auto input = Utf8(folder);
    winand::cli::UpdateRuntime(winand::cli::Action::Remove, input);
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
        output.Write(Value{Value::Object{{L"folder", Value{utf16(input)}}}});
    return 0;
}
int RuntimeDefaultAction(const std::filesystem::path& folder, bool clear, winand::cli::Output& output) {
    if (clear && !folder.empty()) throw std::runtime_error("Use either a folder or --clear");
    if (!clear && folder.empty()) throw std::runtime_error("Expected a folder or --clear");
    if (clear) {
        const auto file = winand::cli::RegistryPath();
        const winand::cli::RegistryLock lock(file);
        auto registry = winand::cli::LoadRegistry(file);
        if (registry.preferred) {
            registry.preferred.reset();
            winand::cli::SaveRegistry(file, registry);
        }
        if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
            output.Write(Value{Value::Object{{L"default", Value{}}}});
        return 0;
    }
    const auto input = Utf8(folder);
    winand::cli::UpdateRuntime(winand::cli::Action::Default, input);
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
        output.Write(Value{Value::Object{{L"folder", Value{utf16(input)}}}});
    return 0;
}

int RuntimeGraphicsAction(const std::filesystem::path& selected,
                          const std::string& requested_mode, Output& output) {
    winand::ipc::RuntimeGraphicsMode mode;
    if (requested_mode == "auto") mode = winand::ipc::RuntimeGraphicsMode::automatic;
    else if (requested_mode == "gpu") mode = winand::ipc::RuntimeGraphicsMode::gpu;
    else if (requested_mode == "software") mode = winand::ipc::RuntimeGraphicsMode::software;
    else throw std::runtime_error("Graphics mode must be auto, gpu, or software");

    const auto root = RuntimeRoot(selected);
    winand::ipc::WriteRuntimeGraphicsConfig(root, mode);
    if (output.Options().format == OutputFormat::json ||
        output.Options().format == OutputFormat::jsonl) {
        output.Write(Value{Value::Object{
            {L"runtime", Value{root.wstring()}},
            {L"graphics_mode", Value{utf16(requested_mode)}}
        }});
    } else {
        output.WriteLine("Graphics mode set to " + requested_mode +
            "; GPU is preferred and software is used when unavailable.");
    }
    return 0;
}
} // namespace winand::commands
