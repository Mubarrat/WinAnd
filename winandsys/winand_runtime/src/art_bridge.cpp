#include "android_engine.h"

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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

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

struct JavaVmOption {
    char* option;
    void* extra;
};

struct JavaVmArguments {
    int version;
    int count;
    JavaVmOption* options;
    unsigned char ignore_unrecognized;
};

static_assert(sizeof(JavaVmOption) == 16 && sizeof(JavaVmArguments) == 24);

thread_local bool tracing_vm_faults;
thread_local unsigned vm_faults_logged;

LONG CALLBACK TraceVmFault(EXCEPTION_POINTERS* exception) {
    const auto& record = *exception->ExceptionRecord;
    if (!tracing_vm_faults || record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        record.NumberParameters < 2 || vm_faults_logged == 12)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto pc = reinterpret_cast<const void*>(exception->ContextRecord->Rip);
    Dl_info info{};
    MEMORY_BASIC_INFORMATION mapping{};
    VirtualQuery(pc, &mapping, sizeof(mapping));
    dladdr(pc, &info);
    // The libc guest FS handler recovers the canonical stack-canary load.
    if (info.dli_fname && record.ExceptionInformation[0] == 0 &&
        record.ExceptionInformation[1] == 0x28) {
        const auto* code = static_cast<const unsigned char*>(pc);
        if (code[0] == 0x64 && (code[1] & 0xfb) == 0x48 && code[2] == 0x8b)
            return EXCEPTION_CONTINUE_SEARCH;
    }
    ++vm_faults_logged;
    const auto base = reinterpret_cast<uintptr_t>(info.dli_fbase ? info.dli_fbase : mapping.AllocationBase);
    std::fprintf(stderr, "ART VM access violation: pc=%p offset=0x%llx module=%s access=%llu address=%p\n",
        pc, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(pc) - base),
        info.dli_fname ? info.dli_fname : "(unmapped guest symbol)",
        static_cast<unsigned long long>(record.ExceptionInformation[0]),
        reinterpret_cast<void*>(record.ExceptionInformation[1]));
    return EXCEPTION_CONTINUE_SEARCH;
}

struct VmFaultTrace {
    void* handler = AddVectoredExceptionHandler(1, TraceVmFault);
    VmFaultTrace() {
        vm_faults_logged = 0;
        tracing_vm_faults = handler != nullptr;
    }
    ~VmFaultTrace() {
        tracing_vm_faults = false;
        if (handler) RemoveVectoredExceptionHandler(handler);
    }
};

std::wstring ProbeJavaVm(const std::filesystem::path& system, void* entry) {
    std::string boot = "-Xbootclasspath:";
    for (const wchar_t* jar : {L"apex/com.android.art/javalib/core-oj.jar",
                               L"apex/com.android.art/javalib/core-libart.jar",
                               L"apex/com.android.art/javalib/okhttp.jar",
                               L"apex/com.android.art/javalib/bouncycastle.jar",
                               L"apex/com.android.art/javalib/apache-xml.jar",
                               L"apex/com.android.i18n/javalib/core-icu4j.jar"}) {
        const std::filesystem::path relative(jar);
        if (!std::filesystem::is_regular_file(system / relative))
            return L"ART VM probe is missing " + relative.wstring();
        if (!boot.ends_with(':')) boot += ':';
        boot += "/" + winand::encode_text(relative.generic_wstring(), winand::Encoding::Utf8);
    }
    char interpreted[] = "-Xint";
    char no_image_compilation[] = "-Xnoimage-dex2oat";
    JavaVmOption options[] = {{boot.data(), nullptr}, {interpreted, nullptr},
                              {no_image_compilation, nullptr}};
    JavaVmArguments args{0x00010006, static_cast<int>(std::size(options)), options, 0};
    using Create = int (BIONIC_CALL *)(void**, void**, JavaVmArguments*);
    const winand::GuestFsScope tls;
    if (!tls.active()) return L"ART VM probe could not install guest FS TLS.";
    const VmFaultTrace trace;
    void* vm = nullptr;
    void* env = nullptr;
    const int result = reinterpret_cast<Create>(entry)(&vm, &env, &args);
    if (result != 0 || !vm || !env)
        return L"ART JNI_CreateJavaVM returned " + std::to_wstring(result) + L".";
    // The first three invocation slots are reserved by JNI.
    using Destroy = int (BIONIC_CALL *)(void*);
    const auto* functions = *static_cast<void***>(vm);
    const int destroyed = reinterpret_cast<Destroy>(functions[3])(vm);
    return L"ART JNI_CreateJavaVM succeeded. DestroyJavaVM returned " +
        std::to_wstring(destroyed) + L". Android Activity startup is unavailable.";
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
        for (const auto& dir : dirs_) {
            if (std::filesystem::is_regular_file(dir / filename))
                return dir / filename;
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
            const winand::PackageFile file(path);
            const auto& plan = gs_plan.empty() &&
                path.filename() == L"libclang_rt.ubsan_standalone-x86_64-android.so" ?
                sanitizer_plan_ : gs_plan;
            const auto sites = plan.empty() ? TranslationSites{} : ReadTranslationSites(plan, file.bytes());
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
    enum class Namespace { Default, System, Art };
    static void* OpenLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Default);
    }

    static void* OpenSystemLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::System);
    }

    static void* OpenArtLibrary(void* context, const char* name, int flags) noexcept {
        return Open(context, name, flags, Namespace::Art);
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
                    if (library_namespace == Namespace::Art) {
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
                        if (filename == L"libnativehelper.so" && !std::filesystem::is_regular_file(path))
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
    std::filesystem::path sanitizer_plan_;
    HMODULE bionic_ = GetModuleHandleW(L"libbionic-win.dll");
    std::map<std::filesystem::path, std::unique_ptr<winand::elf::Image>> images_;
    std::map<void*, size_t> handles_;
    const WinAndDlBackend backend_{this, OpenLibrary, FindSymbol, CloseLibrary, FindAddress,
                                  OpenSystemLibrary, OpenArtLibrary};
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
            wchar_t audit_name[MAX_PATH]{};
            const DWORD audit_length = GetEnvironmentVariableW(
                L"WINAND_ANDROID_SO_AUDIT", audit_name, MAX_PATH);
            if (audit_length >= MAX_PATH)
                return Fail(error, capacity, L"The Android library audit name is too long.",
                            ERROR_INVALID_PARAMETER);
            {
                ArtLibraries audit(system, library_dirs, &imports);
                if (audit_length) {
                    const auto name = winand::encode_text(
                        std::wstring_view(audit_name, audit_length), winand::Encoding::Utf8);
                    selected = audit.Find(name);
                    if (selected.empty())
                        return Fail(error, capacity, L"Android audit library was not staged: " +
                            std::wstring(audit_name), ERROR_MOD_NOT_FOUND);
                }
                const winand::PackageFile library(selected);
                audit.LoadGuestUnwinder();
                std::wstring missing;
                for (const auto& name : winand::elf::Image::NeededLibraries(library.bytes())) {
                    if (!ProvidedByBionic(name) && audit.Find(name).empty())
                        missing += L"\n" + winand::decode_text(name);
                }
                if (!missing.empty())
                    return Fail(error, capacity, L"The staged Android image is missing library dependencies:\n" +
                        selected.wstring() + missing, ERROR_MOD_NOT_FOUND);
                audit.Load(selected);
            }
            if (!imports.empty()) {
                std::string message = "Unresolved ELF symbols (" + std::to_string(imports.size()) + "):\n";
                for (const auto& [name, modules] : imports) {
                    message += "  " + name + " [";
                    const char* separator = "";
                    for (const auto& module : modules) {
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
            if (audit_length) {
                const auto message = L"ELF import audit passed for " + selected.filename().wstring() + L".";
                return Fail(error, capacity, message, ERROR_NOT_SUPPORTED);
            }
            wchar_t probe[2]{};
            const bool probe_vm = GetEnvironmentVariableW(L"WINAND_ART_VM_PROBE", probe, 2) == 1 &&
                                  probe[0] == L'1';
            wchar_t plan_path[32768]{};
            const auto plan_length = probe_vm ?
                GetEnvironmentVariableW(L"WINAND_ART_GS_PLAN", plan_path, std::size(plan_path)) : 0;
            if (plan_length >= std::size(plan_path))
                throw std::runtime_error("Guest GS plan path is too long");
            wchar_t sanitizer_plan[32768]{};
            if (probe_vm && GetEnvironmentVariableW(L"WINAND_ART_UBSAN_PLAN", sanitizer_plan,
                    std::size(sanitizer_plan)) >= std::size(sanitizer_plan))
                throw std::runtime_error("UBSan translation plan path is too long");
            ArtLibraries libraries(system, library_dirs, nullptr, sanitizer_plan);
            libraries.LoadGuestUnwinder();
            SeedBuildProperties(system);
            if (probe_vm && (setenv("ANDROID_I18N_ROOT", "/apex/com.android.i18n", 0) != 0 ||
                             setenv("ANDROID_TZDATA_ROOT", "/apex/com.android.tzdata", 0) != 0))
                throw std::runtime_error("Cannot initialize the guest ICU environment");
            const auto& image = libraries.Load(art, false, plan_path);
            auto* create = image.FindFunction("JNI_CreateJavaVM");
            if (!create)
                return Fail(error, capacity, L"The staged ART library has no JNI_CreateJavaVM export.",
                            ERROR_PROC_NOT_FOUND);
            if (probe_vm && plan_length) {
                const winand::GuestGsTranslationScope gs;
                return Fail(error, capacity, ProbeJavaVm(system, create), ERROR_NOT_SUPPORTED);
            }
            if (probe_vm)
                return Fail(error, capacity, ProbeJavaVm(system, create), ERROR_NOT_SUPPORTED);
        } catch (const std::exception& failure) {
            return Fail(error, capacity, L"Android library could not be loaded:\n" + selected.wstring() + L"\n" +
                winand::decode_text(failure.what()), ERROR_NOT_SUPPORTED);
        }
        return Fail(error, capacity,
            L"ART loaded from:\n" + art.wstring() +
            L"\n\nThe initial ELF import audit passed and ART's library initializers ran."
            L"\nAndroid VM startup and Activity launch are unavailable in this build."
            L"\n\nThe staged x86-64 AOSP ART probe has stalled at Linux guest GS thread setup."
            L"\nTo audit a staged library, set WINAND_ANDROID_SO_AUDIT to its filename before launching WinAnd.",
            ERROR_NOT_SUPPORTED);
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
