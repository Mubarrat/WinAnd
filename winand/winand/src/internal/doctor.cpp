#include "cli/cli.h"

#include "encoding.h"
#include "package_file.h"
#include "internal/runtime_registry.h"

#include <windows.h>

#include <memory>
#include <stdexcept>

namespace winand::cli {
namespace {

using Bytes = std::span<const char>;

unsigned Number(Bytes bytes, size_t offset, size_t width) {
    if (offset > bytes.size() || width > bytes.size() - offset)
        throw std::runtime_error("Truncated PE runtime header");
    unsigned result = 0;
    for (size_t index = 0; index < width; ++index)
        result |= unsigned(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    return result;
}

struct RuntimeInfo {
    unsigned architecture;
    bool package_abi = false;
    bool legacy_abi = false;
};

bool ProbeFsHardware(const std::filesystem::path& runtime) noexcept {
    const auto path = runtime / L"libbionic-win.dll";
    const auto module = LoadLibraryExW(path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) return false;
    using Probe = bool (__attribute__((sysv_abi)) *)();
    const auto probe = reinterpret_cast<Probe>(GetProcAddress(module, "winand_guest_fs_hardware_available"));
    bool active = false;
    try {
        active = probe && probe();
    } catch (...) {
        active = false;
    }
    FreeLibrary(module);
    return active;
}

RuntimeInfo Probe(Bytes bytes) {
    const size_t pe = Number(bytes, 60, 4);
    if (Number(bytes, 0, 2) != IMAGE_DOS_SIGNATURE || Number(bytes, pe, 4) != IMAGE_NT_SIGNATURE)
        throw std::runtime_error("Expected a Windows PE DLL");
    if (pe > bytes.size() || bytes.size() - pe < 24)
        throw std::runtime_error("Truncated Windows PE header");
    RuntimeInfo info{Number(bytes, pe + 4, 2)};
    const size_t sections = Number(bytes, pe + 6, 2);
    const auto optional_size = Number(bytes, pe + 20, 2);
    if (!(Number(bytes, pe + 22, 2) & IMAGE_FILE_DLL))
        throw std::runtime_error("Expected a Windows DLL");
    const size_t optional = pe + 24;
    if (optional_size > bytes.size() - optional || optional_size < 2)
        throw std::runtime_error("Invalid Windows PE optional header");
    const auto magic = Number(bytes, optional, 2);
    if (magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC && magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        throw std::runtime_error("Unsupported Windows PE format");
    const size_t directories = magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC ? 96 : 112;
    if (optional_size < directories + 8 || !Number(bytes, optional + directories - 4, 4))
        return info;
    const size_t table = optional + optional_size;
    if (sections > (bytes.size() - table) / 40)
        throw std::runtime_error("Invalid Windows PE section table");

    const auto section_bytes = [&](unsigned rva) -> Bytes {
        for (size_t index = 0; index < sections; ++index) {
            const auto section = table + 40 * index;
            const auto address = Number(bytes, section + 12, 4);
            const size_t length = Number(bytes, section + 16, 4);
            const size_t raw = Number(bytes, section + 20, 4);
            if (rva >= address && rva - address < length && raw <= bytes.size() &&
                length <= bytes.size() - raw) {
                const auto delta = rva - address;
                return bytes.subspan(raw + delta, length - delta);
            }
        }
        return {};
    };

    const auto directory = Number(bytes, optional + directories, 4);
    if (!directory)
        return info;
    const auto exports = section_bytes(directory);
    const auto count = Number(exports, 24, 4);
    const auto names = section_bytes(Number(exports, 32, 4));
    if (count > names.size() / 4 || count > 1'000'000)
        throw std::runtime_error("Invalid Windows PE export names");
    for (size_t index = 0; index < count; ++index) {
        const auto raw = section_bytes(Number(names, index * 4, 4));
        if (raw.empty())
            continue;
        auto name = std::string_view(raw.data(), (std::min)(raw.size(), size_t{64}));
        const auto end = name.find('\0');
        if (end == name.npos)
            continue;
        name = name.substr(0, end);
        info.package_abi |= name == "WinAndLaunchPackagesV1" || name == "WinAndLaunchV1";
        info.legacy_abi |= name == "WinAndLaunch";
    }
    return info;
}

const char* Architecture(unsigned value) {
    switch (value) {
    case IMAGE_FILE_MACHINE_AMD64: return "x64";
    case IMAGE_FILE_MACHINE_ARM64: return "ARM64";
    case IMAGE_FILE_MACHINE_I386: return "x86";
    default: return "unknown";
    }
}

unsigned HostArchitecture() {
#if defined(_M_ARM64)
    return IMAGE_FILE_MACHINE_ARM64;
#elif defined(_M_X64)
    return IMAGE_FILE_MACHINE_AMD64;
#else
    return IMAGE_FILE_MACHINE_I386;
#endif
}

void Doctor(const std::string& folder, Output& output) {
    const auto host = HostArchitecture();
    const bool json = output.Options().format == OutputFormat::json || output.Options().format == OutputFormat::jsonl;
    if (!json)
        output.WriteLine(std::string("WinAnd host: ") + Architecture(host));
    auto catalog = folder.empty() ? RegisteredRuntimes() : stub::RuntimeCatalog{};
    if (!folder.empty())
        catalog.folders.push_back(std::filesystem::absolute(std::filesystem::path(utf16(folder))));
    if (!json && !catalog.error.empty())
        output.WriteLine("Runtime discovery: " + encode_text(catalog.error, Encoding::Utf8));
    if (!json && catalog.folders.empty())
        output.WriteLine("No runtime folders to inspect. Use --winandsys or register a folder.");

    bool compatible = false;
    Value::Array runtimes;
    for (size_t index = 0; index < catalog.folders.size(); ++index) {
        const auto& runtime = catalog.folders[index];
        const bool preferred = catalog.preferred == index;
        Value::Object record{{L"folder", Value{runtime.wstring()}}, {L"preferred", Value{preferred}}};
        if (!json)
            output.WriteText(encode_text(runtime.wstring(), Encoding::Utf8) + (preferred ? " (default)" : "") + ": ");
        try {
            const PackageFile dll(runtime / L"winand_runtime.dll");
            const auto info = Probe(dll.bytes());
            const bool fs_hardware = ProbeFsHardware(runtime);
            const bool matches = info.architecture == host;
            compatible |= matches && info.package_abi;
            if (json) {
                record.emplace(L"architecture", Value{utf16(Architecture(info.architecture))});
                record.emplace(L"package_abi_v1", Value{info.package_abi});
                record.emplace(L"legacy_abi", Value{info.legacy_abi});
                record.emplace(L"architecture_matches", Value{matches});
                record.emplace(L"fs_mode", Value{utf16(fs_hardware ? "wrfsbase" : "aot_thunk")});
                record.emplace(L"syscall_mode", Value{utf16("fused_call+veh")});
            } else {
                std::string line = std::string(Architecture(info.architecture)) + ", package ABI V1 " +
                    (info.package_abi ? "present" : "missing") + ", legacy ABI " +
                    (info.legacy_abi ? "present" : "missing") + ", fs_mode=" +
                    (fs_hardware ? "wrfsbase" : "aot_thunk") + ", syscall_mode=fused_call+veh";
                if (!matches)
                    line += ", architecture mismatch";
                output.WriteLine(line);
            }
        } catch (const std::runtime_error& error) {
            if (json)
                record.emplace(L"error", Value{decode_text(error.what())});
            else
                output.WriteLine(error.what());
        }
        if (json)
            runtimes.push_back(Value{std::move(record)});
    }
    if (json) {
        Value::Object report{{L"host_architecture", Value{utf16(Architecture(host))}},
                             {L"runtimes", Value{std::move(runtimes)}}};
        if (!catalog.error.empty())
            report.emplace(L"discovery_error", Value{catalog.error});
        output.Write(Value{std::move(report)});
    }
    if (!compatible)
        throw std::runtime_error("No compatible package runtime was found");
}

} // namespace

} // namespace winand::cli

namespace winand::commands {
int DoctorAction(const std::filesystem::path& runtime, winand::cli::Output& output) {
    const auto folder = runtime.empty() ? std::string{} : encode_text(runtime.wstring(), Encoding::Utf8);
    winand::cli::Doctor(folder, output);
    return 0;
}
}
