#include "android_engine.h"
#include "art_vm_startup.h"

#include "elf_image.h"
#include "encoding.h"
#include "package_file.h"
#include "json.h"
#include "libdl/dlfcn.h"
#include "libc/sys/system_properties.h"
#include "libc/stdlib.h"
#include "libc/tls.h"
#include "winand/dl_backend.h"

#include <algorithm>
#include <bcrypt.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <optional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace {

void RecordDiagnostic(std::wstring event, std::wstring stage, std::wstring severity,
                      std::wstring message, std::wstring module = {}, std::wstring symbol = {}) noexcept {
    try {
        SYSTEMTIME utc{};
        ::GetSystemTime(&utc);
        wchar_t timestamp[32]{};
        swprintf_s(timestamp, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                   utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds);
        using winand::Value;
        Value::Object fields{{L"protocolVersion", Value{1.0}}, {L"timestamp", Value{std::wstring(timestamp)}},
            {L"event", Value{std::move(event)}}, {L"stage", Value{std::move(stage)}},
            {L"severity", Value{std::move(severity)}}, {L"message", Value{std::move(message)}},
            {L"processId", Value{static_cast<double>(::GetCurrentProcessId())}},
            {L"threadId", Value{static_cast<double>(::GetCurrentThreadId())}}};
        if (!module.empty()) fields.emplace(L"module", Value{std::move(module)});
        if (!symbol.empty()) fields.emplace(L"symbol", Value{std::move(symbol)});
        auto line = "WINAND_DIAGNOSTIC " + winand::encode_text(Value{std::move(fields)}.serialize(0),
                                                             winand::Encoding::Utf8) + "\n";
        std::fputs(line.c_str(), stderr);
        std::fflush(stderr);
    } catch (...) {
        // Diagnostics must not interrupt Android startup.
    }
}

const wchar_t bridge_module_anchor = L'\0';

struct TranslationSites {
    std::vector<uint64_t> gs;
    std::vector<uint64_t> syscalls;
};

TranslationSites ReadTranslationSites(const std::filesystem::path& path, std::span<const char> image) {
    const auto plan = winand::JsonDeserializer::Load(path);
    const auto digest = plan.string({L"sha256"});
    const auto* field = plan.lookup({L"sites"});
    const auto* sites = field ? std::get_if<winand::Value::Array>(&field->data) : nullptr;
    const auto version = plan.number({L"version"});
    if ((version != 3 && version != 4) || !digest || !sites || image.size() > UINT32_MAX)
        throw std::runtime_error("Invalid guest GS plan");

    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("Cannot open guest GS plan hash provider");
    unsigned char hash[32];
    const auto status = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<unsigned char*>(const_cast<char*>(image.data())),
        static_cast<ULONG>(image.size()), hash, sizeof(hash));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw std::runtime_error("Cannot hash ELF for guest GS plan");
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring actual;
    for (const auto byte : hash) {
        actual += hex[byte >> 4];
        actual += hex[byte & 15];
    }
    if (actual != *digest) throw std::runtime_error("Guest GS plan does not match the staged ELF");

    const auto addresses = [](const winand::Value::Array& records) {
        std::vector<uint64_t> result;
        result.reserve(records.size());
        for (const auto& entry : records) {
            const auto address = entry.number({L"address"});
            if (!address || *address < 0 || *address > UINT32_MAX || std::floor(*address) != *address)
                throw std::runtime_error("Invalid address in ELF translation plan");
            result.push_back(static_cast<uint64_t>(*address));
        }
        return result;
    };
    TranslationSites result{addresses(*sites), {}};
    if (version == 4) {
        const auto* syscall_field = plan.lookup({L"syscalls"});
        const auto* syscalls = syscall_field ? std::get_if<winand::Value::Array>(&syscall_field->data) : nullptr;
        if (!syscalls) throw std::runtime_error("Translation plan is missing inline syscall records");
        result.syscalls = addresses(*syscalls);
    }
    return result;
}

std::filesystem::path BridgeDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, &bridge_module_anchor, &module))
        throw std::runtime_error("Cannot locate the ART bridge DLL");
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(module, path, 32768);
    if (!length || length >= 32768)
        throw std::runtime_error("Cannot read the ART bridge DLL path");
    return std::filesystem::path(std::wstring_view(path, length)).parent_path();
}

bool ProvidedByBionic(std::string_view name) {
    return name == "libc.so" || name == "libm.so" || name == "libdl.so" || name == "libdl_android.so" ||
           name == "libstatspull.so" || name == "libstatssocket.so";
}

void SeedBuildProperties(const std::filesystem::path& system) {
    // Android init normally publishes these from partition properties.
    // Advertise the ABIs this host can execute.
    winand_property_seed("ro.product.cpu.abilist", "x86_64");
    winand_property_seed("ro.product.cpu.abilist32", "");
    winand_property_seed("ro.product.cpu.abilist64", "x86_64");
    const auto path = system / L"build.prop";
    if (!std::filesystem::is_regular_file(path)) return;
    const winand::PackageFile file(path);
    std::string_view rest(file.bytes().data(), file.bytes().size());
    while (!rest.empty()) {
        const auto newline = rest.find('\n');
        auto line = rest.substr(0, newline);
        rest = newline == rest.npos ? std::string_view{} : rest.substr(newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto separator = line.find('=');
        if (line.empty() || line.front() == '#' || separator == line.npos ||
            line.find('\0') != line.npos) continue;
        const std::string name(line.substr(0, separator));
        const std::string value(line.substr(separator + 1));
        winand_property_seed(name.c_str(), value.c_str());
    }
}

class ArtLibraries {
public:
    using MissingImports = std::map<std::string, std::set<std::string>>;

    ArtLibraries(const std::filesystem::path& system, const std::vector<std::filesystem::path>& dirs,
                 MissingImports* missing = nullptr, std::filesystem::path sanitizer_plan = {})
        : system_(system), dirs_(dirs), missing_(missing),
          sanitizer_plan_(std::move(sanitizer_plan)),
          previous_backend_(winand_set_dl_backend(&backend_)) {}

    ~ArtLibraries() { winand_set_dl_backend(previous_backend_); }

    void LoadGuestUnwinder() {
        const auto path = Find("libwinand-unwind.so");
        if (!path.empty()) unwinder_ = &Load(path, true);
    }

    std::filesystem::path Find(std::string_view name) const {
        const auto filename = std::filesystem::path(winand::decode_text(name));
        if (filename != filename.filename() || filename.empty() ||
            filename == L"." || filename == L"..")
            throw std::runtime_error("Invalid ELF dependency name");
        // Dependencies repeatedly refer to the same installed libraries.
        // Cache successful lookups per loader; never cache a missing file.
        const std::lock_guard lock(paths_mutex_);
        if (const auto cached = paths_.find(filename); cached != paths_.end()) return cached->second;
        for (const auto& dir : dirs_) {
            const auto candidate = dir / filename;
            if (std::filesystem::is_regular_file(candidate)) {
                paths_.emplace(filename,candidate);
                return candidate;
            }
        }
        return {};
    }

    const winand::elf::Image& Load(const std::filesystem::path& path, bool uses_bionic = false,
                                  const std::filesystem::path& gs_plan = {}) {
        const auto [entry, inserted] = images_.try_emplace(path);
        if (!inserted) {
            if (!entry->second)
                throw std::runtime_error("Circular ELF dependency: " + path.filename().string());
            return *entry->second;
        }
        try {
            wchar_t profile_value[2]{};
            const bool profile = !missing_ && ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF", profile_value, 2) == 1 && profile_value[0] == L'1';
            const auto file_start = profile ? ::GetTickCount64() : 0;
            const winand::PackageFile file(path);
            const auto file_done = profile ? ::GetTickCount64() : 0;
            const auto& plan = gs_plan.empty() &&
                path.filename() == L"libclang_rt.ubsan_standalone-x86_64-android.so" ?
                sanitizer_plan_ : gs_plan;
            const auto sites = plan.empty() ? TranslationSites{} : ReadTranslationSites(plan, file.bytes());
            if (profile) {
                const auto plan_done = ::GetTickCount64();
                const auto name = winand::encode_text(path.filename().wstring(), winand::Encoding::Utf8);
                std::fprintf(stderr, "[WinAnd ELF] %s: open=%llu ms, read+verify translation plan=%llu ms\n",
                    name.c_str(), static_cast<unsigned long long>(file_done - file_start),
                    static_cast<unsigned long long>(plan_done - file_done));
                std::fflush(stderr);
            }
            const auto relative = path.lexically_relative(system_).generic_u8string();
            std::string guest_path;
            if (!relative.empty() && !relative.starts_with(u8"../")) {
                guest_path = (relative.starts_with(u8"apex/") ? "/" : "/system/") +
                    std::string(relative.begin(), relative.end());
            } else {
                const auto host = path.generic_u8string();
                if (host.size() >= 3 && host[1] == u8':' && host[2] == u8'/')
                    guest_path = "/mnt/" + std::string(1, static_cast<char>(host[0])) +
                        std::string(host.begin() + 2, host.end());
            }
            std::vector<const winand::elf::Image*> dependencies;
            winand::elf::Image::ReportMissingImport report;
            if (missing_) {
                report = [&](std::string_view symbol) {
                    (*missing_)[std::string(symbol)].insert(winand::encode_text(
                        path.filename().wstring(), winand::Encoding::Utf8));
                };
            }
            entry->second = std::make_unique<winand::elf::Image>(file.bytes(),
                [&](std::string_view symbol) -> void* {
                    if (unwinder_ && symbol.starts_with("_Unwind_")) {
                        if (auto* address = unwinder_->FindSymbol(symbol)) return address;
                    }
                    for (const auto* dependency : dependencies) {
                        if (auto* address = dependency->FindSymbol(symbol))
                            return address;
                    }
                    if (!uses_bionic || !bionic_)
                        return nullptr;
                    const std::string name(symbol);
                    return reinterpret_cast<void*>(GetProcAddress(bionic_, name.c_str()));
                },
                [&](std::string_view name) {
                    if (ProvidedByBionic(name)) {
                        if (!bionic_)
                            throw std::runtime_error("libbionic-win.dll is unavailable");
                        uses_bionic = true;
                        return;
                    }
                    const auto dependency = Find(name);
                    if (dependency.empty())
                        throw std::runtime_error("Missing ELF dependency: " + std::string(name));
                    dependencies.push_back(&Load(dependency));
                }, guest_path, std::move(report), winand::elf::Image::Initialization::deferred,
                [&](std::string_view name) -> std::optional<winand::elf::Image::TlsSymbol> {
                    for (const auto* dependency : dependencies) {
                        if (auto symbol = dependency->FindTlsSymbol(name)) return symbol;
                    }
                    return std::nullopt;
                }, std::span<const winand::elf::Image::CodePatch>{}, sites.gs, sites.syscalls);
            if (!missing_ && ::IsDebuggerPresent()) {
                try {
                    const auto host = std::filesystem::absolute(path).u8string();
                    entry->second->PublishDebugMapping(std::string_view(reinterpret_cast<const char*>(host.data()), host.size()));
                } catch (...) {} // Debug announcements are optional.
            }
            entry->second->Initialize();
            return *entry->second;
        } catch (...) {
            if (entry->second) handles_.erase(entry->second.get());
            images_.erase(entry);
            throw;
        }
    }

private:
    const winand::elf::Image* unwinder_ = nullptr;
    enum class Namespace { Default, System, Art, Conscrypt };
    static void* OpenLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Default);
    }

    static void* OpenSystemLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::System);
    }

    static void* OpenArtLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Art);
    }

    static void* OpenConscryptLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Conscrypt);
    }

    static void* Open(void* context, const char* name, int flags, Namespace library_namespace) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        try {
            void* handle = &libraries;
            if (name && !ProvidedByBionic(name)) {
                std::filesystem::path path;
                if (library_namespace != Namespace::Default) {
                    const std::filesystem::path filename(winand::decode_text(name));
                    if (filename.empty() || filename != filename.filename() ||
                        filename == L"." || filename == L"..") return nullptr;
                    if (library_namespace == Namespace::Conscrypt) {
                        path = libraries.system_ / L"apex/com.android.conscrypt/lib64" / filename;
                    } else if (library_namespace == Namespace::Art) {
                        path = libraries.system_ / L"apex/com.android.art/lib64" / filename;
                        if (filename == L"libicu_jni.so" && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.i18n/lib64" / filename;
                    } else {
                        path = libraries.system_ / L"lib64" / filename;
                        // The staged system public library list exports these i18n APEX libraries.
                        const bool public_icu = filename == L"libicu.so" || filename == L"libicui18n.so" ||
                            filename == L"libicuuc.so";
                        if (public_icu && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.i18n/lib64" / filename;
                        const bool art_system_library = filename == L"libnativehelper.so" ||
                            filename == L"libjdwp.so" || filename == L"libdt_socket.so";
                        if (art_system_library && !std::filesystem::is_regular_file(path))
                            path = libraries.system_ / L"apex/com.android.art/lib64" / filename;
                    }
                    if (!std::filesystem::is_regular_file(path)) return nullptr;
                } else {
                    path = libraries.Find(name);
                }
                if (path.empty() || ((flags & RTLD_NOLOAD) && !libraries.images_.contains(path)))
                    return nullptr;
                handle = const_cast<winand::elf::Image*>(&libraries.Load(path));
            } else if (name) {
                handle = libraries.bionic_;
                if (!handle) return nullptr;
            }
            ++libraries.handles_[handle];
            return handle;
        } catch (const std::exception& failure) {
            std::fprintf(stderr, "ART dlopen(%s): %s\n", name ? name : "(null)", failure.what());
            return nullptr;
        } catch (...) {
            return nullptr;
        }
    }

    static void* FindSymbol(void* context, void* handle, const char* name) noexcept {
        auto& libraries = *static_cast<ArtLibraries*>(context);
        if (handle && !libraries.handles_.contains(handle)) return nullptr;
        if (!handle || handle == &libraries) {
            for (const auto& [path, image] : libraries.images_) {
                if (image) {
                    if (auto* address = image->FindSymbol(name)) return address;
                }
            }
        } else if (handle != libraries.bionic_) {
            return static_cast<winand::elf::Image*>(handle)->FindSymbol(name);
        }
        return libraries.bionic_
            ? reinterpret_cast<void*>(GetProcAddress(libraries.bionic_, name)) : nullptr;
    }

    static int CloseLibrary(void* context, void* handle) noexcept {
        auto& handles = static_cast<ArtLibraries*>(context)->handles_;
        const auto entry = handles.find(handle);
        if (entry == handles.end()) return -1;
        if (--entry->second == 0) handles.erase(entry);
        return 0;
    }

    static int FindAddress(void* context, const void* address, Dl_info* info) noexcept {
        const auto& libraries = *static_cast<ArtLibraries*>(context);
        for (const auto& [path, image] : libraries.images_) {
            winand::elf::Image::AddressInfo entry{};
            if (image && image->DescribeAddress(address, entry)) {
                *info = {entry.path, entry.base, entry.symbol_name, entry.symbol_address};
                return 1;
            }
        }
        return 0;
    }

    const std::filesystem::path& system_;
    const std::vector<std::filesystem::path>& dirs_;
    MissingImports* missing_;
    mutable std::mutex paths_mutex_;
    mutable std::map<std::filesystem::path,std::filesystem::path> paths_;
    std::filesystem::path sanitizer_plan_;
    HMODULE bionic_ = GetModuleHandleW(L"libbionic-win.dll");
    std::map<std::filesystem::path, std::unique_ptr<winand::elf::Image>> images_;
    std::map<void*, size_t> handles_;
    const WinAndDlBackend backend_{this, OpenLibrary, FindSymbol, CloseLibrary, FindAddress,
                                  OpenSystemLibrary, OpenArtLibrary, OpenConscryptLibrary};
    const WinAndDlBackend* previous_backend_;
};

int Fail(wchar_t* error, std::uint32_t capacity, std::wstring_view message, int code) {
    if (error && capacity) {
        const auto length = std::min<std::size_t>(capacity - 1, message.size());
        std::copy_n(message.data(), length, error);
        error[length] = L'\0';
    }
    return code;
}

std::wstring SaveImportAudit(const std::string& message) {
    wchar_t directory[MAX_PATH];
    const DWORD length = GetTempPathW(MAX_PATH, directory);
    if (!length || length >= MAX_PATH) return {};
    wchar_t filename[MAX_PATH];
    if (!GetTempFileNameW(directory, L"WAN", 0, filename)) return {};
    std::ofstream report(std::filesystem::path(filename), std::ios::binary | std::ios::trunc);
    report.write(message.data(), static_cast<std::streamsize>(message.size()));
    report.close();
    if (report) return filename;
    DeleteFileW(filename);
    return {};
}

int WINAPI Start(const WinAndGuestV1* guest, void** session, wchar_t* error, std::uint32_t capacity) {
    if (!guest || !guest->runtime_folder || !session)
        return Fail(error, capacity, L"Invalid ART bridge launch request.", ERROR_INVALID_PARAMETER);
    *session = nullptr;

    try {
        const auto system = std::filesystem::path(guest->runtime_folder).parent_path() / L"system";
        const auto android = BridgeDirectory() / L"android";
        const auto staged = system / L"apex/com.android.art/lib64/libart.so";
        const auto bundled = android / L"libart.so";
        const auto& art = std::filesystem::is_regular_file(bundled) ? bundled : staged;
        if (!std::filesystem::is_regular_file(art))
            return Fail(error, capacity, L"ART is missing. Expected the staged x86-64 library at:\n" +
                bundled.wstring() + L"\n" + staged.wstring(), ERROR_FILE_NOT_FOUND);

        auto selected = art;
        const wchar_t* stage = L"elf.loading";
        try {
            std::vector<std::filesystem::path> library_dirs{
                android, staged.parent_path(), system / L"lib64"};
            if (std::filesystem::is_directory(system / L"apex")) {
                for (const auto& apex : std::filesystem::directory_iterator(system / L"apex")) {
                    if (apex.is_directory())
                        library_dirs.push_back(apex.path() / L"lib64");
                }
            }
            std::sort(library_dirs.begin() + 3, library_dirs.end());
            ArtLibraries::MissingImports imports;
            {
                ArtLibraries audit(system, library_dirs, &imports);
                const winand::PackageFile library(selected);
                audit.LoadGuestUnwinder();
                std::wstring missing;
                for (const auto& name : winand::elf::Image::NeededLibraries(library.bytes())) {
                    if (!ProvidedByBionic(name) && audit.Find(name).empty()) {
                        const auto dependency = winand::decode_text(name);
                        RecordDiagnostic(L"elf.dependency.missing", stage, L"error",
                                         L"Missing staged dependency: " + dependency, selected.filename().wstring());
                        missing += L"\n" + dependency;
                    }
                }
                if (!missing.empty())
                    return Fail(error, capacity, L"The staged Android image is missing library dependencies:\n" +
                        selected.wstring() + missing, ERROR_MOD_NOT_FOUND);
                RecordDiagnostic(L"elf.imports.started", L"elf.loading", L"information",
                                 L"Resolving staged ELF dependencies", selected.filename().wstring());
                const auto art_audit_start = ::GetTickCount64();
                audit.Load(selected);
                std::fprintf(stderr, "[WinAnd ART] ART import audit: %llu ms\n",
                    static_cast<unsigned long long>(::GetTickCount64() - art_audit_start));
            }
            if (!imports.empty()) {
                std::string message = "Unresolved ELF symbols (" + std::to_string(imports.size()) + "):\n";
                for (const auto& [name, modules] : imports) {
                    message += "  " + name + " [";
                    const char* separator = "";
                    for (const auto& module : modules) {
                        RecordDiagnostic(L"elf.import.unresolved", L"elf.loading", L"error",
                                         L"Unresolved ELF import", winand::decode_text(module), winand::decode_text(name));
                        message += separator + module;
                        separator = ", ";
                    }
                    message += "]\n";
                }
                std::fputs(message.c_str(), stderr);
                OutputDebugStringA(message.c_str());
                auto dialog = winand::decode_text(message);
                if (const auto report = SaveImportAudit(message); !report.empty()) {
                    const auto newline = dialog.find(L'\n');
                    dialog.insert(newline + 1, L"Full report: " + report + L"\n\n");
                }
                return Fail(error, capacity, dialog, ERROR_PROC_NOT_FOUND);
            }
            RecordDiagnostic(L"elf.imports.completed", L"elf.loading", L"information",
                             L"ART dependencies resolved", art.filename().wstring());
            auto art_plan = art;
            art_plan += L".winand-gs.json";
            const auto sanitizer = system / L"lib64/libclang_rt.ubsan_standalone-x86_64-android.so";
            auto ubsan_plan = sanitizer;
            ubsan_plan += L".winand-gs.json";
            if (!std::filesystem::is_regular_file(art_plan) ||
                (std::filesystem::is_regular_file(sanitizer) && !std::filesystem::is_regular_file(ubsan_plan))) {
                const auto message = L"ART startup requires staged guest translation plans: " +
                    art_plan.wstring() + L" and " + ubsan_plan.wstring();
                RecordDiagnostic(L"art.translation.missing", L"art.vm.startup", L"error", message);
                return Fail(error, capacity, message, ERROR_FILE_NOT_FOUND);
            }
            ArtLibraries libraries(system, library_dirs, nullptr, ubsan_plan);
            libraries.LoadGuestUnwinder();
            SeedBuildProperties(system);
            if (setenv("ANDROID_I18N_ROOT", "/apex/com.android.i18n", 0) != 0 ||
                             setenv("ANDROID_TZDATA_ROOT", "/apex/com.android.tzdata", 0) != 0)
                throw std::runtime_error("Cannot initialize the guest ICU environment");
            stage = L"art.initialization";
            RecordDiagnostic(L"art.initializers.started", stage, L"information",
                             L"Mapping ART and running ELF initializers", art.filename().wstring());
            const auto art_load_start = ::GetTickCount64();
            const auto& image = libraries.Load(art, false, art_plan);
            std::fprintf(stderr, "[WinAnd ART] ART ELF load: %llu ms\n",
                static_cast<unsigned long long>(::GetTickCount64() - art_load_start));
            RecordDiagnostic(L"art.initializers.completed", L"art.initialization", L"information",
                             L"ART ELF initializers returned", art.filename().wstring());
            auto* create = image.FindFunction("JNI_CreateJavaVM");
            if (!create)
                return Fail(error, capacity, L"The staged ART library has no JNI_CreateJavaVM export.",
                            ERROR_PROC_NOT_FOUND);
            stage = L"framework.imports";
            selected = system / L"lib64/libandroid_runtime.so";
            const auto module = selected.filename().wstring();
            RecordDiagnostic(L"framework.imports.started", stage, L"information",
                             L"Resolving framework ELF dependencies", module);
            ArtLibraries::MissingImports framework_imports;
            {
                ArtLibraries framework(system, library_dirs, &framework_imports);
                framework.LoadGuestUnwinder();
                const auto framework_audit_start = ::GetTickCount64();
                framework.Load(selected);
                std::fprintf(stderr, "[WinAnd ART] Framework import audit: %llu ms\n",
                    static_cast<unsigned long long>(::GetTickCount64() - framework_audit_start));
                if (::GetEnvironmentVariableA("WINAND_ART_JDWP_CONNECT", nullptr, 0)) {
                    stage = L"jdwp.imports";
                    for (const auto* agent : {"libopenjdkjvmti.so", "libjdwp.so", "libdt_socket.so", "libnpt.so"}) {
                        const auto path = framework.Find(agent);
                        if (path.empty())
                            throw std::runtime_error("Missing staged ART debug library: " + std::string(agent));
                        framework.Load(path);
                    }
                }
            }
            for (const auto& [symbol, requesters] : framework_imports) {
                for (const auto& requester : requesters)
                    RecordDiagnostic(L"elf.import.unresolved", stage, L"error",
                                     L"Unresolved ELF import", winand::decode_text(requester),
                                     winand::decode_text(symbol));
            }
            if (!framework_imports.empty()) {
                const auto message = L"Unresolved framework or JDWP ELF symbols: " +
                    std::to_wstring(framework_imports.size());
                RecordDiagnostic(L"framework.imports.failed", stage, L"error", message, module);
                return Fail(error, capacity, message, ERROR_PROC_NOT_FOUND);
            }
            stage = L"framework.imports";
            RecordDiagnostic(L"framework.imports.completed", stage, L"information",
                             L"Framework ELF dependencies resolved", module);
            stage = L"framework.initialization";
            RecordDiagnostic(L"framework.initializers.started", stage, L"information",
                             L"Loading Android framework runtime", module);
            const auto framework_load_start = ::GetTickCount64();
            const auto& framework = libraries.Load(selected);
            std::fprintf(stderr, "[WinAnd ART] Framework ELF load: %llu ms\n",
                static_cast<unsigned long long>(::GetTickCount64() - framework_load_start));
            auto* register_framework = framework.FindFunction("registerFrameworkNatives");
            if (!register_framework)
                throw std::runtime_error("Missing registerFrameworkNatives export");
            RecordDiagnostic(L"framework.initializers.completed", stage, L"information",
                             L"Framework ELF initializers returned", module);
            stage = L"art.vm.startup";
            RecordDiagnostic(L"art.vm.started", stage, L"information", L"Calling JNI_CreateJavaVM");
            const winand::GuestGsTranslationScope gs;
            bool created = false;
            const auto result = winand::runtime::StartJavaVm(system, create, register_framework, created);
            RecordDiagnostic(created ? L"art.vm.created" : L"art.vm.failed", stage,
                             created ? L"information" : L"error", result);
            if (created)
                RecordDiagnostic(L"activity.launch.unavailable", L"activity.launch", L"error", result);
            return Fail(error, capacity, result, ERROR_NOT_SUPPORTED);
        } catch (const std::exception& failure) {
            RecordDiagnostic(L"android.library.load.failed", stage, L"error",
                             winand::decode_text(failure.what()), selected.filename().wstring());
            return Fail(error, capacity, L"Android library could not be loaded:\n" + selected.wstring() + L"\n" +
                winand::decode_text(failure.what()), ERROR_NOT_SUPPORTED);
        }
    } catch (...) {
        return Fail(error, capacity, L"Unable to inspect the staged ART library.", ERROR_INVALID_DATA);
    }
}

// Start returns a failure until the bridge can create an ART session.
void WINAPI Surface(void*, const WinAndSurfaceV1*) {}
void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void*, const WinAndInputV1*) {}
int WINAPI Frame(void*) { return ERROR_NOT_SUPPORTED; }
void WINAPI Stop(void*) {}

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}
