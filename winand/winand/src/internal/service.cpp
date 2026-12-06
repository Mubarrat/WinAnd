#include "cli/cli.h"
#include "encoding.h"
#include "internal/runtime_registry.h"
#include "winand/runtime_namespace.h"
#include "winand/runtime_services.h"

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {
namespace fs = std::filesystem;
namespace ipc = winand::ipc;

struct Installation {
    fs::path root;
    fs::path broker;
    std::wstring alias;
};

Installation Select(const std::string& input) {
    fs::path bin;
    if (input.empty()) {
        const auto catalog = RegisteredRuntimes();
        if (catalog.preferred)
            bin = catalog.folders[*catalog.preferred];
        else if (catalog.folders.size() == 1)
            bin = catalog.folders.front();
        else
            throw std::runtime_error("Select a WinAndSys installation with --runtime or set a default runtime");
    } else {
        bin = fs::path(utf16(input));
        if (!fs::is_regular_file(bin / L"winandsys.exe"))
            bin /= L"bin";
    }
    bin = fs::canonical(bin);
    const auto broker = bin / L"winandsys.exe";
    if (!fs::is_regular_file(broker))
        throw std::runtime_error("Selected runtime does not contain winandsys.exe");
    const auto root = bin.parent_path();
    return {root, broker, ipc::ResolveRuntimeIdentity(root).alias_prefix};
}

uint64_t Revision() {
    FILETIME time{};
    GetSystemTimePreciseAsFileTime(&time);
    return (uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

Value::Object Describe(const Installation& runtime, const ipc::RuntimeService& service) {
    const auto state = ipc::RuntimeServiceRunning(runtime.alias, service.name) ? L"running" : L"stopped";
    return {{L"name", Value{service.name}}, {L"state", Value{std::wstring(state)}},
            {L"automatic", Value{service.enabled}}};
}

void Print(const Installation& runtime, const ipc::RuntimeService& service, Output& output) {
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
        output.Write(Value{Describe(runtime, service)});
    else
        output.WriteLine(encode_text(service.name, Encoding::Utf8) + "\t" +
            (ipc::RuntimeServiceRunning(runtime.alias, service.name) ? "running" : "stopped"));
}
} // namespace

} // namespace winand::cli

namespace winand::commands {
namespace fs = std::filesystem;
using namespace winand::cli;
namespace {
std::string PathText(const fs::path& path) { return encode_text(path.wstring(), Encoding::Utf8); }
}

int ServiceAddAction(const fs::path& selected, const fs::path& path,
                     const std::string& input_name, bool manual, Output& output) {
    const auto runtime = winand::cli::Select(PathText(selected));
    const auto file = fs::canonical(path);
    if (!fs::is_regular_file(file) || _wcsicmp(file.extension().c_str(), L".exe"))
        throw std::runtime_error("Expected a service executable");
    const ipc::RuntimeService entry{ipc::NormalizeServiceName(
        input_name.empty() ? file.stem().wstring() : utf16(input_name)),
        file, !manual, winand::cli::Revision()};
    ipc::WriteRuntimeService(runtime.root, entry, false);
    winand::cli::Print(runtime, entry, output);
    return 0;
}

int ServiceListAction(const fs::path& selected, Output& output) {
    const auto runtime = winand::cli::Select(PathText(selected));
    auto entries = ipc::ReadRuntimeServices(runtime.root);
    std::ranges::sort(entries, {}, &ipc::RuntimeService::name);
    Value::Array records;
    Table table{
        .title = {},
        .columns = {"Service Name", "State", "Automatic"},
        .rows = {}
    };
    for (const auto& entry : entries) {
        if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl) {
            records.push_back(Value{winand::cli::Describe(runtime, entry)});
        } else {
            table.rows.push_back({
                encode_text(entry.name, Encoding::Utf8),
                ipc::RuntimeServiceRunning(runtime.alias, entry.name) ? "running" : "stopped",
                entry.enabled ? "yes" : "no"
            });
        }
    }
    if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
        output.Write(Value{Value::Object{{L"services", Value{std::move(records)}}}});
    else output.Write(table);
    return 0;
}

int ServiceAction(const std::string& action, const fs::path& selected, const std::string& input_name,
                  Output& output) {
    const auto runtime = winand::cli::Select(PathText(selected));
    const auto key = ipc::NormalizeServiceName(utf16(input_name));
    auto entries = ipc::ReadRuntimeServices(runtime.root);
    auto entry = std::ranges::find(entries, key, &ipc::RuntimeService::name);
    if (entry == entries.end()) throw std::runtime_error("Service is not registered in the selected runtime");
    if (action == "remove") {
        ipc::RemoveRuntimeService(runtime.root, key);
        if (output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl)
            output.Write(Value{Value::Object{{L"name", Value{key}}}});
        return 0;
    }
    if (action == "stop") {
        entry->enabled = false;
        ipc::WriteRuntimeService(runtime.root, *entry, true);
    } else if (action == "start" || action == "restart") {
        const bool running = ipc::RuntimeServiceRunning(runtime.alias, key);
        if (action == "restart" || !running || !entry->enabled) {
            entry->enabled = true;
            entry->revision = winand::cli::Revision();
            ipc::WriteRuntimeService(runtime.root, *entry, true);
        }
        const auto lease = ipc::BrokerLease::Connect(runtime.root, runtime.broker);
    }
    if (action == "status" || output.Options().format == OutputFormat::json ||
        output.Options().format == OutputFormat::jsonl)
        winand::cli::Print(runtime, *entry, output);
    return 0;
}
} // namespace winand::commands
