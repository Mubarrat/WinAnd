#include "elf_bundle.h"
#include "guest_execution_admission_test_helpers.h"
#include "elf_image.h"
#include "elf_plt_ranges.h"
#include "elf_unwind_cfi.h"
#include "encoding.h"
#include "package_file.h"
#include "wfb11.h"
#include "libc/fcntl.h"
#include "libc/unistd.h"
#include "libdl/dlfcn.h"
#include "libc/android/dlext.h"
#include "libc/link.h"
#include "libc/guest_code_identity.h"
#include "libc/tls.h"
#include "libc/sys/ucontext.h"
#include "guest_fs_patch.h"
#include "winand/guest_segment_base_thunk.h"
#include "winand/invoke_published_guest_code.h"

#include <Windows.h>
#include <immintrin.h>
#include "winand/dl_backend.h"

#include <algorithm>
#include <array>
#include <span>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>

static_assert(sizeof(android_dlextinfo) == 48);
static_assert(offsetof(android_dlextinfo, library_fd_offset) == 32);
static_assert(offsetof(android_dlextinfo, library_namespace) == 40);
static_assert(sizeof(Elf64_Phdr) == 56);
static_assert(sizeof(dl_phdr_info) == 64);
static_assert(offsetof(dl_phdr_info, dlpi_adds) == 32);

__attribute__((target("fsgsbase")))
static bool try_read_host_segment_bases(uint64_t* fs_base, uint64_t* gs_base) noexcept {
    __try {
        *fs_base = _readfsbase_u64();
        *gs_base = _readgsbase_u64();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int BIONIC_CALL inspect_program_headers(dl_phdr_info* info, size_t size, void* data) {
    if (std::string_view(info->dlpi_name) != static_cast<const char*>(data)) return 0;
    if (size != sizeof(*info) || !info->dlpi_addr || !info->dlpi_adds) return -1;
    constexpr uint32_t pt_gnu_eh_frame = 0x6474e550;
    for (uint16_t index = 0; index < info->dlpi_phnum; ++index) {
        const auto& header = info->dlpi_phdr[index];
        if (header.p_type != pt_gnu_eh_frame) continue;
        if (header.p_filesz < 4) return -1;
        for (uint16_t segment = 0; segment < info->dlpi_phnum; ++segment) {
            const auto& load = info->dlpi_phdr[segment];
            if (load.p_type != 1 || !(load.p_flags & 4) || header.p_vaddr < load.p_vaddr) continue;
            const auto offset = header.p_vaddr - load.p_vaddr;
            if (offset > load.p_filesz || header.p_filesz > load.p_filesz - offset) continue;
            const auto* version = reinterpret_cast<const uint8_t*>(info->dlpi_addr + header.p_vaddr);
            return *version == 1 ? 23 : -1;
        }
    }
    return -1;
}

static winand::elf::GuestExecutionAdmission AdmitForTest(
    std::span<const char> bytes) {
    return winand::runtime::test::CreateVerifiedEmptyAdmission(bytes);
}

static void check_stripped_code_ranges(const std::filesystem::path& fixture_path) {
    const winand::PackageFile fixture(fixture_path);
    const auto execute = [](std::span<const char> bytes, std::string_view guest_path) {
        winand::elf::Image image(bytes, AdmitForTest(bytes), {}, {}, guest_path);
        using Entry = int (BIONIC_CALL *)(int);
        auto* const entry = image.FindFunction("fixture_stripped_entry");
        if (!entry)
            throw std::runtime_error("Stripped ELF fixture lost its dynamic entrypoint");
        const auto result = winand::guest::InvokeGuestCodeEntry(
            reinterpret_cast<Entry>(entry), 13);
        if (result != 42)
            throw std::runtime_error(
                "A hidden function without symbol metadata was not dispatched from its .eh_frame FDE");
    };
    execute(fixture.bytes(), "/system/lib64/libstripped-code-ranges.so");

    // Repeat after removing the optional section-header table. The loader must
    // discover .eh_frame through PT_GNU_EH_FRAME and PT_LOAD alone.
    std::vector<char> sectionless(fixture.bytes().begin(), fixture.bytes().end());
    std::fill(sectionless.begin() + 40, sectionless.begin() + 48, 0);
    std::fill(sectionless.begin() + 58, sectionless.begin() + 64, 0);
    execute(sectionless, "/system/lib64/libsectionless-code-ranges.so");
}

static void check_program_header_iteration(const winand::PackageFile& dependency) {
    // Arrange
    char path[] = "/apex/fixture/lib64/elf_dependency.so";

    // Act
    int loaded;
    {
        const winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()), {}, {}, path);
        loaded = dl_iterate_phdr(inspect_program_headers, path);
    }
    const int unloaded = dl_iterate_phdr(inspect_program_headers, path);

    // Assert
    if (loaded != 23 || unloaded != 0)
        throw std::runtime_error("Guest dl_iterate_phdr did not expose mapped unwind metadata");
}

static void check_deferred_initializers(const winand::PackageFile& dependency) {
    // Arrange
    winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()), {}, {}, {}, {},
                            winand::elf::Image::Initialization::deferred);
    const auto* value = static_cast<const int*>(image.FindSymbol("fixture_dependency_value"));
    auto* reader = image.FindSymbol("fixture_dependency_read");
    auto* guest_getpid = image.FindSymbol("elf_fused_getpid_fixture");
    auto* hidden_code_pointer = static_cast<int (**)(void)>(
        image.FindSymbol("fixture_hidden_global_code_pointer"));
    if (!value || !reader || !guest_getpid || !hidden_code_pointer || !*hidden_code_pointer)
        throw std::runtime_error("Deferred ELF dependency fixture is missing a required symbol");
    if (*value != 0)
        throw std::runtime_error("Deferred image initialized before publication");

    // Hidden internal functions must be registered even though they are not
    // exported through .dynsym.
    auto* hidden_shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(*hidden_code_pointer));
    if (!hidden_shadow || hidden_shadow == *hidden_code_pointer)
        throw std::runtime_error(
            "Hidden global ELF function did not enter a translated generation");
    using HiddenFunction = int (__attribute__((sysv_abi)) *)();
    const auto hidden_result = reinterpret_cast<HiddenFunction>(hidden_shadow)();
    winand_guest_jit_call_end();
    if (hidden_result != 71)
        throw std::runtime_error("Hidden global ELF function returned an incorrect result");

    // Static ELF SYSCALL instructions must be translated to registered UD2
    // gateway sites and dispatched through the guest syscall layer.
    auto* syscall_shadow = winand_guest_jit_call_begin(guest_getpid);
    if (!syscall_shadow || syscall_shadow == guest_getpid)
        throw std::runtime_error("Static ELF syscall function did not enter a translated generation");
    using GetPid = long (__attribute__((sysv_abi)) *)();
    const auto guest_process_id = reinterpret_cast<GetPid>(syscall_shadow)();
    winand_guest_jit_call_end();
    if (guest_process_id != static_cast<long>(GetCurrentProcessId()))
        throw std::runtime_error("Static ELF syscall gateway did not dispatch getpid");

    // A static ELF function registered by libdl must be lazily translated by
    // the generation-aware entry API on its first call. Its shadow reads the
    // same relocated data address while the original function bytes remain
    // the authoritative source for later generations.
    auto* reader_shadow = winand_guest_jit_call_begin(reader);
    if (!reader_shadow || reader_shadow == reader)
        throw std::runtime_error("Static ELF function did not enter a translated generation");
    using Reader = int (__attribute__((sysv_abi)) *)();
    const auto read_value = reinterpret_cast<Reader>(reader_shadow);
    {
        struct CallEnd final {
            ~CallEnd() { winand_guest_jit_call_end(); }
        } call_end;
        if (read_value() != 0)
            throw std::runtime_error("Static ELF shadow did not read the current data value");
    }

    // Act
    image.Initialize();

    // Assert
    if (*value != 19) throw std::runtime_error("Deferred ELF constructor did not execute");
    reader_shadow = winand_guest_jit_call_begin(reader);
    if (!reader_shadow)
        throw std::runtime_error("Static ELF shadow was unavailable after initialization");
    {
        struct CallEnd final {
            ~CallEnd() { winand_guest_jit_call_end(); }
        } call_end;
        if (reinterpret_cast<Reader>(reader_shadow)() != 19)
            throw std::runtime_error("Static ELF shadow did not observe initialized data");
    }
}

static void check_process_entry(const std::filesystem::path& executable_path) {
    const winand::PackageFile executable(executable_path);
    const winand::elf::Image image(executable.bytes(), AdmitForTest(executable.bytes()), {}, {},
        "/system/bin/guest-fixture", {}, winand::elf::Image::Initialization::deferred);
    const auto entry = reinterpret_cast<std::uintptr_t>(image.EntryPoint());
    const auto phdr = reinterpret_cast<std::uintptr_t>(image.ProgramHeaders());
    const auto base = reinterpret_cast<std::uintptr_t>(image.MappingBase());
    if (!entry || !phdr || !image.ProgramHeaderCount() ||
        image.ProgramHeaderEntrySize() != sizeof(Elf64_Phdr) ||
        entry < base || entry >= base + image.MappingSize() ||
        phdr < base || phdr >= base + image.MappingSize())
        throw std::runtime_error("ELF process entry metadata is missing or outside its mapping");
}

static void check_parallel_image_mapping(const winand::PackageFile& dependency) {
    constexpr size_t count = 8;
    std::array<std::unique_ptr<winand::elf::Image>, count> images;
    std::array<std::exception_ptr, count> failures;
    std::array<std::jthread, count> workers;
    for (size_t index = 0; index < count; ++index) {
        workers[index] = std::jthread([&, index] {
            try {
                const auto path = "/apex/fixture/lib64/parallel_" + std::to_string(index) + ".so";
                images[index] = std::make_unique<winand::elf::Image>(dependency.bytes(), AdmitForTest(dependency.bytes()),
                    winand::elf::Image::ResolveFunction{}, winand::elf::Image::LoadDependency{},
                    path, winand::elf::Image::ReportMissingImport{},
                    winand::elf::Image::Initialization::deferred);
            } catch (...) {
                failures[index] = std::current_exception();
            }
        });
    }
    for (auto& worker : workers) worker.join();
    for (const auto& failure : failures)
        if (failure) std::rethrow_exception(failure);
    for (const auto& image : images)
        if (!image || !image->FindSymbol("fixture_dependency_value"))
            throw std::runtime_error("Parallel ELF mapping did not publish every image");
}

static void check_android_system_namespace() {
    struct NamespaceCalls {
        int exported_opens{};
        int child_opens{};
        int creates{};
        int links{};
        int oat_opens{};
        android_namespace_t* system{};
        android_namespace_t* art{};
        android_namespace_t* statsd{};
        android_namespace_t* child{};
        uint64_t last_extension_flags{};
    } calls;
    const WinAndDlBackend backend{&calls, nullptr, nullptr, nullptr, nullptr,
        [](void* context, const char* name, int flags) noexcept -> void* {
            if (std::string_view(name) != "libandroid.so" || flags != RTLD_NOW) return nullptr;
            ++static_cast<NamespaceCalls*>(context)->exported_opens;
            return context;
        },
        [](void* context, const char* name, int flags) noexcept -> void* {
            if (std::string_view(name) != "libopenjdk.so" || flags != RTLD_NOW) return nullptr;
            ++static_cast<NamespaceCalls*>(context)->exported_opens;
            return context;
        }, nullptr,
        [](void* context, const char* name, int flags) noexcept -> void* {
            if (std::string_view(name) != "libstats-fixture.so" || flags != RTLD_NOW) return nullptr;
            ++static_cast<NamespaceCalls*>(context)->exported_opens;
            return context;
        },
        [](void* context, const char* name, const char* library_path,
           const char* default_path, uint64_t type, const char* permitted_path,
           android_namespace_t* parent) noexcept -> android_namespace_t* {
            auto& state = *static_cast<NamespaceCalls*>(context);
            if (std::string_view(name) != "clns-test" || library_path ||
                std::string_view(default_path) != "/mnt/C/app/lib" || type != 1 ||
                std::string_view(permitted_path) != "/data:/mnt/expand" || parent != state.system)
                return nullptr;
            ++state.creates;
            state.child = reinterpret_cast<android_namespace_t*>(&state.child);
            return state.child;
        },
        [](void* context, android_namespace_t* from, android_namespace_t* to,
           const char* sonames) noexcept {
            auto& state = *static_cast<NamespaceCalls*>(context);
            if (from != state.child || to != state.system ||
                std::string_view(sonames) != "libandroid.so:liblog.so") return false;
            ++state.links;
            return true;
        },
        [](void* context, android_namespace_t* library_namespace, const char* name,
           int flags, uint64_t extension_flags) noexcept -> void* {
            auto& state = *static_cast<NamespaceCalls*>(context);
            state.last_extension_flags = extension_flags;
            if (flags != RTLD_NOW) return nullptr;
            if (!library_namespace && extension_flags == ANDROID_DLEXT_FORCE_LOAD &&
                std::string_view(name) ==
                    "/apex/com.android.art/javalib/oat/x86_64/boot.odex") {
                ++state.oat_opens;
                return context;
            }
            if (library_namespace == state.child && std::string_view(name) == "libapp.so") {
                ++state.child_opens;
                return context;
            }
            if ((library_namespace == state.system && std::string_view(name) == "libandroid.so") ||
                (library_namespace == state.art && std::string_view(name) == "libopenjdk.so") ||
                (library_namespace == state.statsd && std::string_view(name) == "libstats-fixture.so")) {
                ++state.exported_opens;
                return context;
            }
            return nullptr;
        }};
    const auto* previous = winand_set_dl_backend(&backend);
    calls.system = android_get_exported_namespace("system");
    calls.art = android_get_exported_namespace("com_android_art");
    calls.statsd = android_get_exported_namespace("com_android_os_statsd");
    android_namespace_t* worker_namespace{};
    std::thread worker([&] { worker_namespace = android_get_exported_namespace("system"); });
    worker.join();
    android_dlextinfo options{};
    options.flags = ANDROID_DLEXT_USE_NAMESPACE;
    options.library_namespace = android_get_exported_namespace("system");
    const auto* unknown = android_get_exported_namespace("unknown");
    const auto* opened = android_dlopen_ext("libandroid.so", RTLD_NOW, &options);
    const auto* invalid_flags = android_dlopen_ext("libandroid.so", -1, &options);
    options.flags = ANDROID_DLEXT_USE_NAMESPACE | ANDROID_DLEXT_FORCE_LOAD;
    const auto* force_loaded = android_dlopen_ext("libandroid.so", RTLD_NOW, &options);
    const bool force_load_forwarded = calls.last_extension_flags ==
        (ANDROID_DLEXT_USE_NAMESPACE | ANDROID_DLEXT_FORCE_LOAD);
    options.flags = ANDROID_DLEXT_USE_NAMESPACE | ANDROID_DLEXT_RESERVED_ADDRESS;
    const auto* reserved_address = android_dlopen_ext("libandroid.so", RTLD_NOW, &options);
    options.flags = ANDROID_DLEXT_USE_NAMESPACE;
    const auto* system_namespace = options.library_namespace;
    options.library_namespace = android_get_exported_namespace("com_android_art");
    const bool distinct = options.library_namespace && options.library_namespace != system_namespace;
    const auto* art = android_dlopen_ext("libopenjdk.so", RTLD_NOW, &options);
    const auto* art_namespace = options.library_namespace;
    options.library_namespace = android_get_exported_namespace("com_android_os_statsd");
    const bool statsd_distinct = options.library_namespace && options.library_namespace != system_namespace &&
        options.library_namespace != art_namespace;
    const auto* statsd = android_dlopen_ext("libstats-fixture.so", RTLD_NOW, &options);
    options.flags = ANDROID_DLEXT_FORCE_LOAD;
    options.library_namespace = nullptr;
    const auto* apex_oat = android_dlopen_ext(
        "/apex/com.android.art/javalib/oat/x86_64/boot.odex", RTLD_NOW, &options);
    const bool apex_force_load_forwarded = calls.last_extension_flags == ANDROID_DLEXT_FORCE_LOAD;
    auto* child = android_create_namespace("clns-test", nullptr, "/mnt/C/app/lib", 1,
        "/data:/mnt/expand", calls.system);
    const bool created = child && child == calls.child;
    const bool linked = android_link_namespaces(child, calls.system,
        "libandroid.so:liblog.so");
    options.flags = ANDROID_DLEXT_USE_NAMESPACE;
    options.library_namespace = child;
    const auto* app_library = android_dlopen_ext("libapp.so", RTLD_NOW, &options);
    options.library_namespace = nullptr;
    const auto* invalid_namespace = android_dlopen_ext("libandroid.so", RTLD_NOW, &options);
    dlerror();
    winand_set_dl_backend(previous);
    if (unknown || opened != &calls || invalid_flags || force_loaded != &calls ||
        !force_load_forwarded || reserved_address || worker_namespace != calls.system ||
        !distinct || art != &calls ||
        !statsd_distinct || statsd != &calls || apex_oat != &calls ||
        !apex_force_load_forwarded || calls.oat_opens != 1 || !created || !linked ||
        app_library != &calls ||
        invalid_namespace || calls.exported_opens != 4 || calls.creates != 1 ||
        calls.links != 1 || calls.child_opens != 1) {
        throw std::runtime_error("Guest namespaces did not validate or dispatch their opens: " +
            std::to_string(calls.exported_opens) + "," + std::to_string(calls.creates) + "," +
            std::to_string(calls.links) + "," + std::to_string(calls.child_opens) + "," +
            std::to_string(created) + "," + std::to_string(linked));
    }
}

static void check_android_dlopen_ext() {
    bool warned = false;
    android_dlwarning(&warned, [](void* context, const char* message) BIONIC_CALL {
        *static_cast<bool*>(context) = message == nullptr;
    });
    if (!warned) throw std::runtime_error("Guest linker did not report an empty warning");
    android_set_16kb_appcompat_mode(true);
    android_set_16kb_appcompat_mode(false);
    // Arrange
    int opened = 0;
    const WinAndDlBackend backend{&opened,
        [](void* context, const char*, int) noexcept -> void* {
            ++*static_cast<int*>(context);
            return context;
        }, nullptr, nullptr, nullptr};
    const auto* previous = winand_set_dl_backend(&backend);
    android_dlextinfo options{};

    // Act
    const auto* ordinary = android_dlopen_ext("fixture.so", RTLD_NOW, &options);
    options.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
    const auto* extended = android_dlopen_ext("fixture.so", RTLD_NOW, &options);
    const auto* error = dlerror();
    winand_set_dl_backend(previous);

    // Assert
    if (ordinary != &opened || extended || opened != 1 || !error ||
        std::string_view(error).find("unsupported") == std::string_view::npos)
        throw std::runtime_error("Guest android_dlopen_ext did not validate extension flags");
}

static void check_proc_maps(std::string_view path, bool present) {
    // Arrange
    const int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) throw std::runtime_error("Cannot open guest proc maps");
    std::string snapshot;
    char buffer[4096];

    // Act
    int64_t size;
    while ((size = read(fd, buffer, sizeof(buffer))) > 0)
        snapshot.append(buffer, static_cast<size_t>(size));
    const int closed = close(fd);

    // Assert
    if (size < 0 || closed != 0 || (snapshot.find(path) != std::string::npos) != present)
        throw std::runtime_error("Guest proc maps did not reflect the ELF image lifetime");
}

static void check_thread_destructors_pin_guest_image(const winand::PackageFile& dependency) {
    // Arrange
    using Destructor = void (BIONIC_CALL *)(void*);
    using Register = int (BIONIC_CALL *)(Destructor, void*, void*);
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    const auto register_destructor = reinterpret_cast<Register>(
        GetProcAddress(bionic, "__cxa_thread_atexit_impl"));
    if (!register_destructor) throw std::runtime_error("Guest TLS destructor export is missing");
    int result = 0, first = 1, second = 2;
    int* first_args[]{&result, &first};
    int* second_args[]{&result, &second};
    bool registered = false;
    bool pinned = false;
    void* address = nullptr;

    // Act
    std::thread worker([&] {
        {
            const winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()));
            address = image.FindFunction("fixture_tls_destructor");
            const auto callback = reinterpret_cast<Destructor>(address);
            registered = callback && !register_destructor(callback, first_args, address) &&
                !register_destructor(callback, second_args, address);
        }
        MEMORY_BASIC_INFORMATION region{};
        pinned = VirtualQuery(address, &region, sizeof(region)) && region.State == MEM_COMMIT;
    });
    worker.join();
    MEMORY_BASIC_INFORMATION region{};
    const bool released = VirtualQuery(address, &region, sizeof(region)) && region.State != MEM_COMMIT;

    // Assert
    if (!registered || !pinned || result != 21 || !released)
        throw std::runtime_error("Guest TLS destructors did not preserve executable image lifetime");
}

static void check_pthread_destructor_pins_guest_image(const winand::PackageFile& dependency) {
    using Destructor = void (BIONIC_CALL *)(void*);
    using Create = int (BIONIC_CALL *)(int*, Destructor);
    using Set = int (BIONIC_CALL *)(int, const void*);
    using Delete = int (BIONIC_CALL *)(int);
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    const auto create = reinterpret_cast<Create>(GetProcAddress(bionic, "pthread_key_create"));
    const auto set = reinterpret_cast<Set>(GetProcAddress(bionic, "pthread_setspecific"));
    const auto remove = reinterpret_cast<Delete>(GetProcAddress(bionic, "pthread_key_delete"));
    if (!create || !set || !remove) throw std::runtime_error("Guest pthread exports are missing");

    int result = 0, digit = 3, key = -1;
    int* args[]{&result, &digit};
    bool pinned = false;
    bool registered = false;
    void* address = nullptr;
    std::thread worker([&] {
        {
            const winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()));
            address = image.FindFunction("fixture_tls_destructor");
            if (!address) throw std::runtime_error("Guest pthread destructor symbol is missing");
            DWORD previous = 0;
            if (!VirtualProtect(address, 1, PAGE_READONLY, &previous))
                throw std::runtime_error("Cannot disable execution of the guest callback source");
            registered = address && !create(&key, reinterpret_cast<Destructor>(address)) && !set(key, args);
        }
        MEMORY_BASIC_INFORMATION region{};
        pinned = VirtualQuery(address, &region, sizeof(region)) && region.State == MEM_COMMIT;
    });
    worker.join();
    MEMORY_BASIC_INFORMATION region{};
    const bool released = VirtualQuery(address, &region, sizeof(region)) && region.State != MEM_COMMIT;
    if (key != -1) remove(key);
    if (!registered || !pinned || result != 3 || !released)
        throw std::runtime_error("pthread key destructor did not preserve the guest image lifetime");
}

static void check_image_mapping_lifetime(const winand::PackageFile& dependency) {
    constexpr std::string_view path = "/apex/fixture/lib64/elf_dependency.so";
    {
        const winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()), {}, {}, path);
        check_proc_maps(path, true);
    }
    check_proc_maps(path, false);
}

static void check_dynamic_linker(const winand::PackageFile& dependency) {
    // Arrange
    constexpr std::string_view path = "/apex/fixture/lib64/elf_dependency.so";
    winand::elf::Image image(dependency.bytes(), AdmitForTest(dependency.bytes()), {}, {}, path);
    const WinAndDlBackend backend{&image,
        [](void* context, const char* name, int) noexcept -> void* {
            return name && std::string_view(name) == "elf_dependency.so" ? context : nullptr;
        },
        [](void* context, void* handle, const char* name) noexcept -> void* {
            return context == handle ? static_cast<winand::elf::Image*>(context)->FindSymbol(name)
                                     : nullptr;
        },
        [](void* context, void* handle) noexcept { return context == handle ? 0 : -1; },
        [](void* context, const void* address, Dl_info* info) noexcept {
            winand::elf::Image::AddressInfo entry{};
            if (!static_cast<winand::elf::Image*>(context)->DescribeAddress(address, entry)) return 0;
            *info = {entry.path, entry.base, entry.symbol_name, entry.symbol_address};
            return 1;
        }};
    const auto* previous = winand_set_dl_backend(&backend);
    using Read = int (__attribute__((sysv_abi)) *)();

    // Act
    void* handle = dlopen("elf_dependency.so", RTLD_NOW);
    const auto read = reinterpret_cast<Read>(dlsym(handle, "fixture_dependency_read"));
    const auto missing = dlsym(handle, "absent");
    const char* error = dlerror();
    const bool named_error = error && std::string_view(error).find("absent") != std::string_view::npos;
    const bool error_consumed = dlerror() == nullptr;
    Dl_info info{};
    const auto* address = reinterpret_cast<void*>(read);
    const int found_address = dladdr(address, &info);
    const int unknown_address = dladdr(&image, &info);
    const int closed = dlclose(handle);
    winand_set_dl_backend(previous);

    // Assert
    if (!handle || !read || read() != 19 || missing || !named_error || !error_consumed || closed != 0)
        throw std::runtime_error("Guest libdl dispatch failed");
    if (!found_address || unknown_address || !info.dli_fname || !info.dli_sname ||
        info.dli_fname != path || std::string_view(info.dli_sname) != "fixture_dependency_read" ||
        !info.dli_fbase || info.dli_saddr != address)
        throw std::runtime_error("Guest dladdr did not describe its ELF symbol");
}

static void check_dynamic_tls(const winand::elf::Image& module) {
    // Arrange
    using Step = int (__attribute__((sysv_abi)) *)();
    const auto step = reinterpret_cast<Step>(module.FindFunction("fixture_tls_step"));
    if (!step) throw std::runtime_error("ELF TLS fixture export is missing");
    int other = 0;

    // Act
    const int first = step();
    std::thread worker([&] { other = step(); });
    worker.join();
    const int second = step();

    // Assert
    if (first != 41 || other != 41 || second != 43)
        throw std::runtime_error("ELF TLS initialization, alignment, or isolation failed");
}

static void check_initializers(const winand::elf::Image& module) {
    // Arrange
    using Read = int (__attribute__((sysv_abi)) *)();
    const auto read = reinterpret_cast<Read>(module.FindFunction("fixture_init_result"));

    // Act
    const int result = read ? read() : 0;

    // Assert
    if (result != 38)
        throw std::runtime_error("ELF dependency imports or initializer order failed");
}

static thread_local void* expected_fault;
static thread_local bool handled_fault;

static void BIONIC_CALL recover_guest_fault(int signal, bionic_siginfo_t* info, void* context) {
    auto& registers = static_cast<bionic_ucontext_t*>(context)->uc_mcontext.gregs;
    handled_fault = signal == BIONIC_SIGSEGV && info->si_code == 2 &&
        info->si_addr == expected_fault && registers[REG_RDI] == reinterpret_cast<int64_t>(expected_fault);
    registers[REG_RAX] = 42;
    registers[REG_RIP] += 2; // fixture_fault starts with the two-byte faulting load.
}

static void check_guest_exception_bridge(const winand::elf::Image& image) {
    // Arrange
    using Fault = int (BIONIC_CALL *)(const void*);
    const auto fault = reinterpret_cast<Fault>(image.FindFunction("fixture_fault"));
    expected_fault = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    bionic_sigaction previous{};
    bionic_sigaction action{};
    action.sa_flags = BIONIC_SA_SIGINFO;
    action.sa_sigaction = recover_guest_fault;
    if (!fault || !expected_fault || sigaction(BIONIC_SIGSEGV, &action, &previous) != 0)
        throw std::runtime_error("Cannot prepare guest exception fixture");

    // Act
    const int result = winand::guest::InvokeGuestCodeEntry(fault, expected_fault);
    const int restored = sigaction(BIONIC_SIGSEGV, &previous, nullptr);
    const bool freed = VirtualFree(expected_fault, 0, MEM_RELEASE);

    // Assert
    if (!handled_fault || result != 42 || restored != 0 || !freed)
        throw std::runtime_error("Guest SIGSEGV did not resume with the handler's register changes");
}

static void check_missing_import_audit(const winand::PackageFile& file) {
    // Arrange
    std::vector<std::string> missing;

    // Act
    const winand::elf::Image audit(file.bytes(), AdmitForTest(file.bytes()), {},
        [](std::string_view) {}, {}, [&](std::string_view name) { missing.emplace_back(name); });

    // Assert
    const std::vector<std::string> expected{"fixture_dependency_read", "fixture_dependency_tls",
        "fixture_dependency_tls_read", "fixture_dependency_value"};
    if (missing != expected || !audit.FindFunction("fixture_answer"))
        throw std::runtime_error("ELF import audit did not report all missing strong symbols");
}

static void check_guest_cpp_unwind(const wchar_t* fixture_path, const wchar_t* libcxx_path,
                                   const wchar_t* unwind_path) {
    // Arrange
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    const auto resolve_bionic = [bionic](std::string_view name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(bionic, std::string(name).c_str()));
    };
    const winand::PackageFile unwind_file(unwind_path);
    const winand::elf::Image unwind(unwind_file.bytes(), AdmitForTest(unwind_file.bytes()), resolve_bionic);
    const winand::PackageFile libcxx_file(libcxx_path);
    const winand::elf::Image libcxx(libcxx_file.bytes(), AdmitForTest(libcxx_file.bytes()),
        [&](std::string_view name) -> void* {
        if (auto* symbol = unwind.FindSymbol(name)) return symbol;
        return resolve_bionic(name);
    }, [](std::string_view name) {
        if (name != "libc.so" && name != "libm.so" && name != "libdl.so")
            throw std::runtime_error("Unexpected libc++ dependency");
    });
    const winand::PackageFile fixture_file(fixture_path);
    const auto fixture_cfi = winand::elf::detail::ReadEhFrameCfiProgramsFromProgramHeaders(
        fixture_file.bytes());
    const bool has_simple_fde = std::ranges::any_of(fixture_cfi, [](const auto& program) {
        return !program.has_personality_augmentation && !program.has_lsda_encoding &&
            !program.has_fde_augmentation && !program.has_signal_frame &&
            !program.has_legacy_eh_augmentation;
    });
    const bool has_exception_fde = std::ranges::any_of(fixture_cfi, [](const auto& program) {
        return program.has_personality_augmentation || program.has_lsda_encoding ||
            program.has_fde_augmentation || program.has_signal_frame ||
            program.has_legacy_eh_augmentation;
    });
    if (!has_simple_fde || !has_exception_fde)
        throw std::runtime_error("Unwind fixture did not expose both simple and exception FDEs");
    const winand::elf::Image fixture(fixture_file.bytes(), AdmitForTest(fixture_file.bytes()),
        [&](std::string_view name) -> void* {
        if (auto* symbol = libcxx.FindSymbol(name)) return symbol;
        return unwind.FindSymbol(name);
    }, [](std::string_view name) {
        if (name != "libc++.so") throw std::runtime_error("Unexpected unwind fixture dependency");
    });

    // Act: first verify that a non-personality guest FDE is copied to the
    // translated shadow and remains discoverable through the Itanium ABI.
    const winand::GuestFsScope tls;
    if (!tls.active()) throw std::runtime_error("Unable to initialize guest thread state");
    const auto probe = fixture.FindFunction("fixture_unwind_probe");
    auto* shadow = probe ? winand_guest_jit_call_begin(probe) : nullptr;
    if (!shadow) throw std::runtime_error("Static guest unwind probe was not dispatched");
    struct GuestCallEnd final { bool active = true; ~GuestCallEnd() { if (active) winand_guest_jit_call_end(); } } call_end;
    void* fde = nullptr;
    void* function_base = nullptr;
    if (winand_guest_jit_find_unwind_info(shadow, &fde, &function_base) != 1 ||
        !fde || function_base != shadow)
        throw std::runtime_error("Translated guest FDE was not generation-owned");
    struct DwarfEhBases { void* text_base; void* data_base; void* function_base; } bases{};
    using FindFde = void* (BIONIC_CALL *)(void*, void*);
    const auto find_fde = reinterpret_cast<FindFde>(resolve_bionic("_Unwind_Find_FDE"));
    if (!find_fde || find_fde(shadow, &bases) != fde || bases.function_base != shadow)
        throw std::runtime_error("Itanium _Unwind_Find_FDE did not resolve the shadow FDE");
    winand_guest_jit_call_end();
    call_end.active = false;

    // Then retain the existing end-to-end guest C++ exception cleanup test.
    using Catch = int (BIONIC_CALL *)();
    const auto run = reinterpret_cast<Catch>(fixture.FindFunction("fixture_catch_exception"));
    const int result = run ? run() : -1;

    // Assert
    if (result != 42) throw std::runtime_error("Guest C++ exception did not unwind its cleanup frame");
}

static void BIONIC_CALL clear_fs_base() {
    // Legacy fixture callback retained as a callback boundary. WUGE tests must
    // never mutate the Windows FS base to simulate guest TLS behavior.
}

static void BIONIC_CALL unexpected_stack_guard_signal(int) {
    std::terminate();
}

static void check_stack_guard_after_guest_callback(const winand::elf::Image& module) {
    // Arrange
    using Probe = int (BIONIC_CALL *)(void (BIONIC_CALL *)());
    const auto probe = reinterpret_cast<Probe>(module.FindFunction("fixture_stack_guard"));
    const winand::GuestFsScope tls;
    if (!tls.active()) return;

    bionic_sigaction action{};
    bionic_sigaction previous{};
    action.sa_handler = unexpected_stack_guard_signal;
    if (!probe || sigaction(BIONIC_SIGSEGV, &action, &previous) != 0)
        throw std::runtime_error("Unable to set up the guest stack guard test");

    if (winand_register_guest_host_function(module.MappingBase(),
            reinterpret_cast<const void*>(&clear_fs_base)) != 1)
        throw std::runtime_error("Cannot register the native stack guard callback");
    const int result = winand::guest::InvokeGuestCodeEntry(probe, &clear_fs_base);

    if (sigaction(BIONIC_SIGSEGV, &previous, nullptr) != 0 || result != 1)
        throw std::runtime_error("Guest stack guard changed across a native callback");
}

static std::vector<uint64_t> fixture_fs_sites(const winand::PackageFile& file,
                                              const winand::PackageFile& dependency_file) {
    const winand::elf::Image dependency_symbols(dependency_file.bytes(), AdmitForTest(dependency_file.bytes()));
    const winand::elf::Image symbols(file.bytes(), AdmitForTest(file.bytes()),
        [&](std::string_view name) { return dependency_symbols.FindSymbol(name); },
        [](std::string_view name) {
            if (name != "elf_dependency.so")
                throw std::runtime_error("Unexpected ELF fixture dependency");
        }, {}, {}, winand::elf::Image::Initialization::immediate,
        [&](std::string_view name) { return dependency_symbols.FindTlsSymbol(name); });
    std::vector<uint64_t> sites;
    const auto* function = static_cast<const unsigned char*>(
        symbols.FindFunction("fixture_stack_guard"));
    if (!function) throw std::runtime_error("Missing FS fixture function");
    const auto base = reinterpret_cast<uintptr_t>(symbols.MappingBase());
    const auto collect = [&](const unsigned char* code, size_t length) {
        for (size_t index = 0; index + 9 <= length; ++index) {
            const auto* instruction = code + index;
            if (instruction[0] == 0x64 && instruction[1] == 0x48 &&
                instruction[2] == 0x8b && instruction[3] == 0x04 &&
                instruction[4] == 0x25)
                sites.push_back(reinterpret_cast<uintptr_t>(instruction) - base);
        }
    };
    collect(function, 64);
    // The fixture calls its hidden stack-guard reader directly. Follow that
    // call target to include the reader's FS access in the load-time plan.
    const unsigned char* reader = nullptr;
    for (size_t index = 0; index + 5 <= 64; ++index) {
        if (function[index] != 0xe8) continue;
        int32_t relative = 0;
        std::memcpy(&relative, function + index + 1, sizeof(relative));
        const auto target = reinterpret_cast<uintptr_t>(function + index + 5) + relative;
        if (target >= base && target - base < symbols.MappingSize()) {
            reader = reinterpret_cast<const unsigned char*>(target);
            break;
        }
    }
    if (!reader) throw std::runtime_error("Missing hidden FS fixture target");
    collect(reader, 16);
    std::ranges::sort(sites);
    sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
    if (sites.size() != 3) throw std::runtime_error("Unexpected FS fixture instruction count");
    return sites;
}

static void check_imported_dynamic_tls(const winand::elf::Image& module);

static void check_plt_sections_are_wuge_code(
        std::span<const char> bytes,
        const winand::elf::Image::SnapshotCapture& capture) {
    if (bytes.size() < 64) throw std::runtime_error("Truncated ELF fixture header");
    const auto read = [&](size_t offset, size_t width) {
        if (offset > bytes.size() || width > bytes.size() - offset || width > 8)
            throw std::runtime_error("ELF fixture section metadata is out of range");
        std::uint64_t value = 0;
        std::memcpy(&value, bytes.data() + offset, width);
        return value;
    };
    const auto section_offset = read(40, 8);
    const auto section_entry_size = read(58, 2);
    const auto section_count = read(60, 2);
    const auto names_index = read(62, 2);
    if (!section_offset || section_entry_size != 64 || !section_count ||
        names_index >= section_count || section_offset > bytes.size() ||
        section_count > (bytes.size() - section_offset) / section_entry_size)
        return;
    const auto names_header = section_offset + names_index * section_entry_size;
    const auto names_offset = read(static_cast<size_t>(names_header + 24), 8);
    const auto names_size = read(static_cast<size_t>(names_header + 32), 8);
    if (names_offset > bytes.size() || names_size > bytes.size() - names_offset)
        throw std::runtime_error("Truncated ELF fixture section-name table");

    size_t plt_count = 0;
    for (std::uint64_t index = 0; index < section_count; ++index) {
        const auto header = static_cast<size_t>(section_offset + index * section_entry_size);
        const auto name_offset = read(header, 4);
        const auto type = read(header + 4, 4);
        const auto flags = read(header + 8, 8);
        const auto address = read(header + 16, 8);
        const auto size = read(header + 32, 8);
        if (type != 1 || !(flags & 4) || !size || name_offset >= names_size ||
            address > UINT64_MAX - size)
            continue;
        const auto* const name_begin = bytes.data() + names_offset + name_offset;
        const auto remaining = static_cast<size_t>(names_size - name_offset);
        const auto* const name_end = static_cast<const char*>(
            std::memchr(name_begin, 0, remaining));
        if (!name_end) throw std::runtime_error("Unterminated ELF section name");
        const std::string_view name(name_begin, static_cast<size_t>(name_end - name_begin));
        if (name != ".plt" && name != ".plt.sec" && name != ".plt.got" &&
            name != ".iplt")
            continue;
        ++plt_count;
        const bool registered = std::ranges::any_of(capture.guest_code_ranges,
            [&](const auto& range) {
                return range.offset <= address && range.size >= size &&
                    address - range.offset <= range.size - size;
            });
        if (!registered)
            throw std::runtime_error("ELF PLT section was not registered for WUGE dispatch");
        const auto entry_offset = name == ".plt" ? std::uint64_t{16} : std::uint64_t{0};
        if ((name == ".plt" || name == ".plt.sec") && size >= entry_offset + 16) {
            const auto* const entry = reinterpret_cast<const void*>(
                capture.capture_base + address + entry_offset);
            auto* const shadow = winand_guest_jit_call_begin(entry);
            if (!shadow)
                throw std::runtime_error("ELF PLT entry did not receive a WUGE shadow");
            const bool distinct_shadow = shadow != entry;
            winand_guest_jit_call_end();
            if (!distinct_shadow)
                throw std::runtime_error("ELF PLT entry bypassed its WUGE shadow");
        }
    }
    if (!plt_count)
        throw std::runtime_error("ELF fixture has no PLT section to test WUGE admission");
}

// Captures both fixtures at the framework canonical base, round-trips them
// through a bundle file, restores at the (different) app canonical base,
// and verifies byte/symbol/behavior equivalence plus corruption rejection.
static void check_bundle_round_trip(const winand::PackageFile& main_file,
                                    const winand::PackageFile& dependency_file) {
    using Image = winand::elf::Image;
    constexpr std::uint64_t capture_base = winand::elf::kBundleCanonicalBase;
    constexpr std::uint64_t restore_base = winand::elf::kAppBundleCanonicalBase;
    constexpr std::uint64_t slot = winand::elf::kBundleSlotQuantum;

    Image::SnapshotCapture dependency_capture, main_capture;
    std::unique_ptr<Image> dependency;
    {
        dependency.reset(new Image(dependency_file.bytes(), AdmitForTest(dependency_file.bytes()),
            Image::ResolveFunction{},
            Image::LoadDependency{}, "/apex/fixture/lib64/elf_dependency.so", {},
            Image::Initialization::deferred, {}, {}, {}, {}, {}, {}, {}, true,
            capture_base, &dependency_capture));
    }
    const Image module(main_file.bytes(), AdmitForTest(main_file.bytes()),
        [&](std::string_view name) { return dependency->FindSymbol(name); },
        [&](std::string_view name) {
            if (name != "elf_dependency.so")
                throw std::runtime_error("Unexpected bundle fixture dependency");
        }, "/apex/fixture/lib64/elf_fixture.so", {},
        Image::Initialization::deferred,
        [&](std::string_view name) { return dependency->FindTlsSymbol(name); },
        {}, {}, {}, {}, {}, {}, true,
        capture_base + slot, &main_capture);
    check_plt_sections_are_wuge_code(main_file.bytes(), main_capture);

    // Exercise the production loader's program-header-only fallback. Removing
    // the section table must not remove PLT entry admission from WUGE.
    std::vector<char> sectionless_bytes(main_file.bytes().begin(), main_file.bytes().end());
    std::fill(sectionless_bytes.begin() + 40, sectionless_bytes.begin() + 48, 0);
    std::fill(sectionless_bytes.begin() + 58, sectionless_bytes.begin() + 64, 0);
    Image::SnapshotCapture sectionless_capture;
    const Image sectionless(sectionless_bytes, AdmitForTest(sectionless_bytes),
        [&](std::string_view name) { return dependency->FindSymbol(name); },
        [&](std::string_view name) {
            if (name != "elf_dependency.so")
                throw std::runtime_error("Unexpected sectionless fixture dependency");
        }, "/apex/fixture/lib64/elf_fixture-sectionless.so", {},
        Image::Initialization::deferred,
        [&](std::string_view name) { return dependency->FindTlsSymbol(name); },
        {}, {}, {}, {}, {}, {}, true, std::nullopt, &sectionless_capture);
    const auto sectionless_plt =
        winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(sectionless_bytes);
    if (sectionless_plt.empty())
        throw std::runtime_error("Sectionless ELF fixture has no discoverable PLT entries");
    for (const auto& [begin, end] : sectionless_plt) {
        const bool captured = std::ranges::any_of(sectionless_capture.guest_code_ranges,
            [&](const auto& range) {
                return range.offset <= begin && range.size >= end - begin &&
                    begin - range.offset <= range.size - (end - begin);
            });
        if (!captured)
            throw std::runtime_error("Sectionless PLT entry was not registered for WUGE");
        auto* const guest_entry = static_cast<const unsigned char*>(sectionless.MappingBase()) + begin;
        auto* const shadow_entry = winand_guest_jit_call_begin(guest_entry);
        if (!shadow_entry || shadow_entry == guest_entry) {
            if (shadow_entry) winand_guest_jit_call_end();
            throw std::runtime_error("Sectionless PLT entry did not receive a WUGE shadow");
        }
        winand_guest_jit_call_end();
    }

    winand::elf::BundleData data;
    data.canonical_base = restore_base;
    data.arena_size = slot * 2;
    const auto add_image = [&](const char* name, const char* guest_path,
                               const winand::PackageFile& source,
                               const Image::SnapshotCapture& capture,
                               std::uint64_t offset,
                               std::vector<std::string> dependencies) {
        winand::elf::BundleImage image;
        image.name = name;
        image.guest_path = guest_path;
        image.original_sha256 = winand::elf::BundleSha256(source.bytes());
        image.snapshot_sha256 = winand::elf::BundleSha256(
            std::span<const char>(capture.segment_bytes));
        image.canonical_offset = offset;
        image.tls_module_id = capture.tls_module_id;
        image.dependencies = std::move(dependencies);
        image.capture = capture;
        data.images.push_back(std::move(image));
    };
    add_image("elf_dependency.so", "/apex/fixture/lib64/elf_dependency.so",
              dependency_file, dependency_capture, 0, {});
    add_image("elf_fixture.so", "/apex/fixture/lib64/elf_fixture.so",
              main_file, main_capture, slot, {"elf_dependency.so"});
    if (main_capture.guest_code_ranges.empty())
        throw std::runtime_error("ELF fixture did not capture local WUGE code ranges");

    const auto bundle_path = std::filesystem::temp_directory_path() /
        (L"winand-bundle-test-" + std::to_wstring(::GetCurrentProcessId()) + L".bin");
    struct BundleCleanup {
        const std::filesystem::path& path;
        ~BundleCleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); }
    } cleanup{bundle_path};
    std::wstring error;
    {
        auto canonical = data;
        canonical.canonical_base = capture_base;
        if (!winand::elf::WriteFrameworkBundle(canonical, bundle_path, error))
            throw std::runtime_error("Cannot write canonical test bundle");
        winand::elf::FrameworkBundle mapped;
        if (!mapped.Open(bundle_path, error))
            throw std::runtime_error("Cannot open canonical test bundle");
        size_t omitted = 0;
        for (const auto& source : canonical.images) {
            const auto* image = mapped.Find(source.name);
            if (!image) throw std::runtime_error("Missing canonical image");
            size_t retained = 0;
            for (const auto& fixup : source.capture.fixups) {
                if (fixup.kind == Image::SnapshotFixupKind::kGuestPointer) {
                    ++omitted;
                    continue;
                }
                const auto& actual = image->capture.fixups.at(retained++);
                if (actual.offset != fixup.offset || actual.kind != fixup.kind ||
                    actual.aux != fixup.aux || actual.extra != fixup.extra)
                    throw std::runtime_error("Canonical capture changed a process binding");
            }
            if (retained != image->capture.fixups.size())
                throw std::runtime_error("Canonical capture retained redundant guest fixups");
        }
        if (!omitted) throw std::runtime_error("Fixture has no internal guest relocations");
    }
    if (!winand::elf::WriteFrameworkBundle(data, bundle_path, error))
        throw std::runtime_error("Cannot write the test bundle: " +
                                 winand::encode_text(error, winand::Encoding::Utf8));

    {
        auto with_text_fixup = data;
        auto& capture = with_text_fixup.images.back().capture;
        const auto text = std::ranges::find(capture.segments,
            PAGE_EXECUTE_READ, &Image::SnapshotSegment::protection);
        if (text == capture.segments.end() || text->memory_size < sizeof(std::uint64_t))
            throw std::runtime_error("Missing executable segment in bundle fixture");
        capture.fixups.push_back({text->address, Image::SnapshotFixupKind::kHostFunction, 0, 0});
        const auto rejected_path = bundle_path.wstring() + L".text-fixup";
        std::wstring rejected_error;
        if (winand::elf::WriteFrameworkBundle(with_text_fixup, rejected_path, rejected_error)) {
            std::error_code ignored;
            std::filesystem::remove(rejected_path, ignored);
            throw std::runtime_error("Framework bundle writer accepted a source-text fixup");
        }
    }

    {
        auto without_admission = data;
        without_admission.images.front().capture.admission = {};
        const auto rejected_path = bundle_path.wstring() + L".without-admission";
        std::wstring rejected_error;
        if (winand::elf::WriteFrameworkBundle(without_admission, rejected_path, rejected_error)) {
            std::error_code ignored;
            std::filesystem::remove(rejected_path, ignored);
            throw std::runtime_error("Framework bundle writer accepted an image without admission provenance");
        }
    }

    {
        const winand::PackageFile written(bundle_path);
        winand::wfb::WfbHeaderV11 header{};
        if (!winand::wfb::ValidateWfb11Envelope(written.bytes(), header, error) ||
            header.image_count != 2)
            throw std::runtime_error("Framework bundle writer did not emit a sealed WFB1 v11 bundle");
    }

    {
        const winand::PackageFile source(bundle_path);
        for (const std::uint32_t legacy_version : {3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u}) {
            std::vector<char> legacy(source.bytes().begin(), source.bytes().end());
            std::memcpy(legacy.data() + 4, &legacy_version, sizeof(legacy_version));
            const auto legacy_path = bundle_path.wstring() +
                L".v" + std::to_wstring(legacy_version);
            struct LegacyCleanup {
                std::filesystem::path path;
                ~LegacyCleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); }
            } legacy_cleanup{legacy_path};
            std::ofstream output(legacy_path, std::ios::binary | std::ios::trunc);
            output.write(legacy.data(), static_cast<std::streamsize>(legacy.size()));
            output.close();
            if (!output) throw std::runtime_error("Cannot write legacy bundle fixture");
            winand::elf::FrameworkBundle legacy_bundle;
            std::wstring legacy_error;
            if (legacy_bundle.Open(legacy_path, legacy_error))
                throw std::runtime_error("Framework bundle reader accepted an obsolete snapshot version");
        }
    }

    winand::elf::FrameworkBundle bundle;
    {
        using namespace winand::wfb;
        WfbHeaderV11 header{};
        header.wuge_policy_version = 1;
        header.translator_version = 1;
        header.aosp_build_sha256[0] = 1;
        header.bionic_abi_sha256[0] = 1;
        header.image_count = 1;
        header.image_table_va = kMetadataBase + sizeof(header);
        constexpr std::array<char, 8> payload{};
        const std::array<std::span<const char>, 5> slabs{
            payload, payload, payload, payload, payload};
        const auto path = bundle_path.wstring() + L".v11";
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); }
        } cleanup{path};
        const auto check = [&](std::wstring_view reason) {
            if (bundle.Open(path, error) || error.find(reason) == std::wstring::npos ||
                !bundle.data().images.empty())
                throw std::runtime_error("Unexpected WFB1 v11 launch reader result: " +
                    winand::encode_text(error, winand::Encoding::Utf8));
        };
        if (!WriteWfb11Slabs(path, header, slabs, error))
            throw std::runtime_error("Cannot write WFB1 v11 fixture: " +
                winand::encode_text(error, winand::Encoding::Utf8));
        check(L"Unsupported WFB1 v11 image record schema or features");
        header.image_count = 2;
        if (WriteWfb11Slabs(path, header, slabs, error))
            throw std::runtime_error("WFB1 v11 writer accepted an out-of-range image table");
        check(L"Unsupported WFB1 v11 image record schema or features");
        std::fstream output(path, std::ios::in | std::ios::out | std::ios::binary);
        output.seekp(kSlabAlignment);
        output.put(1);
        output.close();
        if (!output)
            throw std::runtime_error("Cannot corrupt WFB1 v11 fixture");
        check(L"file digest mismatch");
    }
    {
        using namespace winand::wfb;
        const winand::PackageFile source(bundle_path);
        std::vector<char> bytes(source.bytes().begin(), source.bytes().end());
        WfbHeaderV11 header{};
        std::memcpy(&header, bytes.data(), sizeof(header));
        const std::uint64_t invalid_offset = header.metadata_ro.file_size;
        std::memcpy(bytes.data() + (header.image_table_va - kMetadataBase),
                    &invalid_offset, sizeof(invalid_offset));
        header.bundle_content_sha256 = ComputeWfb11ContentDigest(bytes);
        std::memcpy(bytes.data(), &header, sizeof(header));
        const auto path = bundle_path.wstring() + L".invalid-directory";
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output)
            throw std::runtime_error("Cannot write malformed WFB1 v11 image directory");
        const bool opened = bundle.Open(path, error);
        bundle.Close();
        std::filesystem::remove(path);
        if (opened || error.find(L"Invalid WFB1 v11 image directory") == std::wstring::npos)
            throw std::runtime_error("WFB1 v11 accepted a sealed invalid image directory");
    }
    if (!bundle.Open(bundle_path, error))
        throw std::runtime_error("Cannot open the test bundle: " +
                                 winand::encode_text(error, winand::Encoding::Utf8));
    {
        // Embedded WINANDAB payloads are allocation-granularity aligned and
        // may have unrelated executable/package bytes on either side.
        const winand::PackageFile source(bundle_path);
        const auto path = bundle_path.wstring() + L".embedded";
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); }
        } cleanup{path};
        const std::vector<char> prefix(winand::wfb::kSlabAlignment, 'x');
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(prefix.data(), static_cast<std::streamsize>(prefix.size()));
        output.write(source.bytes().data(), static_cast<std::streamsize>(source.bytes().size()));
        output.put('y');
        output.close();
        if (!output)
            throw std::runtime_error("Cannot write embedded WFB1 v11 fixture");
        winand::elf::FrameworkBundle embedded;
        if (!embedded.OpenRange(path, prefix.size(), source.bytes().size(), error) ||
            embedded.data().canonical_base != winand::elf::kAppBundleCanonicalBase ||
            embedded.data().images.size() != 2)
            throw std::runtime_error("Embedded WFB1 v11 did not round-trip");
        if (embedded.OpenRange(path, prefix.size(), source.bytes().size() + 1, error))
            throw std::runtime_error("Embedded WFB1 v11 accepted bytes outside its range");
    }
    if (bundle.data().images.size() != 2)
        throw std::runtime_error("Test bundle image count mismatch");
    for (const auto& [name, expected] : std::array{
            std::pair{"elf_dependency.so", &dependency_capture},
            std::pair{"elf_fixture.so", &main_capture}}) {
        auto* entry = bundle.Find(name);
        if (!entry || entry->payload_size < entry->capture.allocation_size ||
            entry->payload_size % (64 * 1024) != 0 ||
            !bundle.Materialize(*entry, error) ||
            entry->capture.segment_bytes != expected->segment_bytes)
            throw std::runtime_error("WFB1 v11 full-image payload did not round-trip");
    }
    const auto* bundled_main = bundle.Find("elf_fixture.so");
    if (!bundled_main || main_capture.unwind_programs.empty() ||
        bundled_main->capture.unwind_programs.size() !=
            main_capture.unwind_programs.size())
        throw std::runtime_error("WFB1 v11 did not round-trip precompiled unwind programs");
    for (size_t index = 0; index < main_capture.unwind_programs.size(); ++index) {
        const auto& expected = main_capture.unwind_programs[index];
        const auto& actual = bundled_main->capture.unwind_programs[index];
        const auto check_mapping = [](std::span<const char> bytes) {
            if (bytes.empty()) return;
            MEMORY_BASIC_INFORMATION info{};
            if (!::VirtualQuery(bytes.data(), &info, sizeof(info)) ||
                info.Type != MEM_MAPPED || info.Protect != PAGE_READONLY)
                throw std::runtime_error("WFB1 v11 unwind bytes were copied out of the read-only file view");
        };
        check_mapping(actual.CieBytes());
        check_mapping(actual.FdeBytes());
        if (actual.function_begin != expected.function_begin ||
            actual.function_end != expected.function_end ||
            actual.code_alignment != expected.code_alignment ||
            actual.data_alignment != expected.data_alignment ||
            actual.return_register != expected.return_register ||
            !std::ranges::equal(actual.CieBytes(), expected.CieBytes()) ||
            !std::ranges::equal(actual.FdeBytes(), expected.FdeBytes()) ||
            actual.has_personality_augmentation != expected.has_personality_augmentation ||
            actual.has_lsda_encoding != expected.has_lsda_encoding ||
            actual.has_fde_augmentation != expected.has_fde_augmentation ||
            actual.has_signal_frame != expected.has_signal_frame ||
            actual.has_legacy_eh_augmentation != expected.has_legacy_eh_augmentation)
            throw std::runtime_error("WFB1 v11 changed a precompiled unwind program");
    }
    if (!bundled_main || bundled_main->capture.guest_code_ranges.size() !=
            main_capture.guest_code_ranges.size())
        throw std::runtime_error("WFB1 v11 did not round-trip local WUGE code ranges");
    if (!bundled_main->capture.admission.IsValid() ||
        !bundled_main->capture.admission.MatchesSourceDigest(bundled_main->original_sha256) ||
        bundled_main->capture.admission.TlsPlanSha256() ==
            std::array<unsigned char, 32>{} ||
        bundled_main->capture.admission.SyscallPlanSha256() ==
            std::array<unsigned char, 32>{})
        throw std::runtime_error("WFB1 v11 did not preserve WUGE admission provenance");
    for (size_t index = 0; index < main_capture.guest_code_ranges.size(); ++index) {
        const auto& expected = main_capture.guest_code_ranges[index];
        const auto& actual = bundled_main->capture.guest_code_ranges[index];
        if (actual.offset != expected.offset || actual.size != expected.size)
            throw std::runtime_error("WFB1 v11 changed a local WUGE code range");
    }

    std::wstring arena_error;
    void* restore_arena = winand::elf::ReserveBundleArena(restore_base, slot * 2, arena_error);
    if (!restore_arena)
        throw std::runtime_error("Cannot reserve direct-map test arena: " +
            winand::encode_text(arena_error, winand::Encoding::Utf8));
    struct ArenaCleanup {
        void* base;
        std::uint64_t size;
        ~ArenaCleanup() {
            if (!base) return;
            ::VirtualFree(base, static_cast<SIZE_T>(size), MEM_RELEASE | 0x00000001);
            ::VirtualFree(base, 0, MEM_RELEASE);
        }
    } arena_cleanup{restore_arena, slot * 2};

    // A prepared payload is bound to its canonical guest address. Reject a
    // caller-selected alternate base before splitting or replacing a
    // placeholder, so a failed request cannot damage the reserved arena.
    if (const auto* entry = bundle.Find("elf_dependency.so")) {
        std::wstring wrong_base_error;
        if (bundle.MapImage(*entry,
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(restore_base + 64 * 1024)),
                wrong_base_error) || wrong_base_error.empty())
            throw std::runtime_error("Framework bundle accepted a noncanonical image mapping base");
    } else {
        throw std::runtime_error("Cannot find direct-map validation fixture image");
    }

    std::int64_t tls_delta = INT64_MIN;
    std::unique_ptr<Image> restored_dependency;
    const auto restore_one = [&](const char* name, std::uint64_t base,
                                 std::span<const char> source,
                                 Image::ResolveFunction resolve,
                                 Image::ResolveTls resolve_tls) {
        auto* entry = bundle.Find(name);
        if (!entry)
            throw std::runtime_error("Cannot find test bundle image");
        if (winand::elf::BundleSha256(source) != entry->original_sha256)
            throw std::runtime_error("Test bundle original hash mismatch");
        void* mapped = bundle.MapImage(*entry,
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(base)), error);
        if (!mapped)
            throw std::runtime_error("Cannot directly map test bundle image: " +
                winand::encode_text(error, winand::Encoding::Utf8));
        void* repeated = bundle.MapImage(*entry,
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(base)), error);
        if (repeated != mapped)
            throw std::runtime_error("Repeated bundle image map did not reuse the canonical view");
        return std::make_unique<Image>(entry->guest_path, entry->capture,
            entry->original_sha256, base,
            std::move(resolve), std::move(resolve_tls),
            Image::Initialization::deferred, true,
            entry->capture.tls_module_id, tls_delta,
            Image::ReportMissingImport{}, 0, true, mapped);
    };
    restored_dependency = restore_one("elf_dependency.so", restore_base,
        dependency_file.bytes(),
        [](std::string_view) { return nullptr; },
        [](std::string_view) { return std::nullopt; });
    auto restored_main = restore_one("elf_fixture.so", restore_base + slot,
        main_file.bytes(),
        [&](std::string_view name) { return restored_dependency->FindSymbol(name); },
        [&](std::string_view name) { return restored_dependency->FindTlsSymbol(name); });
    // Byte equivalence is a pre-initializer property: verify before ctors run.
    const auto verify_bytes = [&](const Image& restored,
                                  const Image::SnapshotCapture& capture) {
        std::set<std::uint64_t> fixup_bytes;
        for (const auto& fixup : capture.fixups)
            for (std::uint64_t i = 0; i < 8; ++i) fixup_bytes.insert(fixup.offset + i);
        const auto* base = static_cast<const unsigned char*>(restored.MappingBase());
        size_t cursor = 0;
        for (const auto& segment : capture.segments) {
            for (std::uint64_t i = 0; i < segment.memory_size; ++i) {
                if (fixup_bytes.contains(segment.address + i)) continue;
                if (base[segment.address + i] !=
                    static_cast<unsigned char>(capture.segment_bytes[cursor + i]))
                    throw std::runtime_error(std::format(
                        "Restored bundle bytes diverged outside fixups at {:#x} "
                        "(restored {:#x}, captured {:#x})",
                        segment.address + i, base[segment.address + i],
                        static_cast<unsigned char>(capture.segment_bytes[cursor + i])));
            }
            cursor += static_cast<size_t>(segment.memory_size);
        }
    };
    verify_bytes(*restored_dependency, dependency_capture);
    verify_bytes(*restored_main, main_capture);
    const auto dependency_payload = bundle.data().images.front().payload_offset;
    // The live unwind registry must keep borrowing valid bytes even after
    // its originating bundle object closes its mapping handles.
    bundle.Close();
    const auto& unwind = main_capture.unwind_programs.front();
    const auto* unwind_pc = reinterpret_cast<const void*>(restore_base + slot +
        unwind.function_begin);
    winand_guest_unwind_program_info unwind_info{};
    std::vector<char> cie(unwind.CieBytes().size());
    std::vector<char> fde(unwind.FdeBytes().size());
    if (winand_guest_jit_copy_static_unwind_program(unwind_pc, &unwind_info,
            cie.data(), cie.size(), fde.data(), fde.size()) != 1 ||
        !std::ranges::equal(cie, unwind.CieBytes()) ||
        !std::ranges::equal(fde, unwind.FdeBytes()))
        throw std::runtime_error("Restored WFB1 v11 unwind bytes did not survive closing its bundle");
    restored_dependency->Initialize();
    restored_main->Initialize();

    // Behavior and symbol offsets must match the cold-loaded images.
    using Answer = int (__attribute__((sysv_abi)) *)(int, int);
    const auto restored_answer =
        reinterpret_cast<Answer>(restored_main->FindFunction("fixture_answer"));
    const auto offset_of = [](const Image& image, const char* symbol) {
        const auto* address = image.FindSymbol(symbol);
        return address ? reinterpret_cast<std::uintptr_t>(address) -
                             reinterpret_cast<std::uintptr_t>(image.MappingBase())
                       : UINT64_MAX;
    };
    if (!restored_answer || restored_answer(3, 5) != 42 ||
        offset_of(*restored_main, "fixture_answer") != offset_of(module, "fixture_answer") ||
        offset_of(*restored_dependency, "fixture_dependency_value") !=
            offset_of(*dependency, "fixture_dependency_value") ||
        offset_of(*restored_main, "fixture_tls_step") != offset_of(module, "fixture_tls_step"))
        throw std::runtime_error("Restored bundle behavior or symbol layout diverged");
    check_dynamic_tls(*restored_main);
    check_imported_dynamic_tls(*restored_main);
    restored_main.reset();
    restored_dependency.reset();

    // Corruption: a flipped payload byte must fail materialization; a
    // flipped manifest byte must fail Open.
    {
        std::vector<char> corrupted;
        {
            const winand::PackageFile source(bundle_path);
            corrupted.assign(source.bytes().begin(), source.bytes().end());
        }
        const auto payload_at = static_cast<size_t>(dependency_payload) + 100;
        corrupted[payload_at] = static_cast<char>(corrupted[payload_at] ^ 0x5a);
        std::ofstream out(bundle_path, std::ios::binary | std::ios::trunc);
        out.write(corrupted.data(), static_cast<std::streamsize>(corrupted.size()));
        out.close();
        winand::elf::FrameworkBundle corrupted_bundle;
        std::wstring corrupted_error;
        if (corrupted_bundle.Open(bundle_path, corrupted_error)) {
            auto* entry = corrupted_bundle.Find("elf_dependency.so");
            if (!entry || corrupted_bundle.Materialize(*entry, corrupted_error))
                throw std::runtime_error("Corrupted bundle payload was accepted");
        }
        corrupted_bundle.Close();
        corrupted[200] = static_cast<char>(corrupted[200] ^ 0x5a); // manifest region
        std::ofstream out2(bundle_path, std::ios::binary | std::ios::trunc);
        out2.write(corrupted.data(), static_cast<std::streamsize>(corrupted.size()));
        out2.close();
        if (!out2)
            throw std::runtime_error("Cannot write corrupted test bundle");
        if (corrupted_bundle.Open(bundle_path, corrupted_error))
            throw std::runtime_error("Corrupted bundle manifest was accepted");
    }
}

static void check_imported_dynamic_tls(const winand::elf::Image& module) {
    using Step = int (BIONIC_CALL *)();
    const auto step = reinterpret_cast<Step>(module.FindFunction("fixture_imported_tls_step"));
    if (!step) throw std::runtime_error("Missing imported TLS fixture");

    const int first = step();
    int other = 0;
    std::thread worker([&] { other = step(); });
    worker.join();
    const int second = step();

    if (first != 24 || other != 24 || second != 25)
        throw std::runtime_error("Imported TLS did not share its dependency's per-thread block");
}

static void check_code_source_immutability(const winand::PackageFile& file) {
    using Image = winand::elf::Image;
    using Fixture = int (BIONIC_CALL *)();
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    const auto original_function = original.FindFunction("elf_patch_fixture");
    if (!original_function || reinterpret_cast<Fixture>(original_function)() != 17)
        throw std::runtime_error("ELF source fixture did not retain its original behavior");

    const Image second(file.bytes(), AdmitForTest(file.bytes()));
    const auto second_function = second.FindFunction("elf_patch_fixture");
    if (!second_function || reinterpret_cast<Fixture>(second_function)() != 17 ||
        reinterpret_cast<Fixture>(original_function)() != 17)
        throw std::runtime_error("Loading another ELF image changed executable source behavior");
}

static void check_guest_gs_patch_execution(const winand::PackageFile& file) {
    using Image = winand::elf::Image;
    using Load = uintptr_t (BIONIC_CALL *)();
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    const auto address = [&](const char* name) {
        const auto function = original.FindFunction(name);
        Image::AddressInfo location{};
        if (!function || !original.DescribeAddress(function, location))
            throw std::runtime_error("Could not locate guest GS fixture");
        return reinterpret_cast<uintptr_t>(function) -
               reinterpret_cast<uintptr_t>(location.base);
    };
    uint64_t sites[] = {address("elf_gs_load_fixture"), address("elf_gs_store_fixture"),
        address("elf_gs_compare_fixture"), address("elf_gs_compare_wide_fixture"),
        address("elf_gs_compare_register_fixture") + 3, address("elf_gs_test_fixture"),
        address("elf_gs_word_load_fixture"), address("elf_gs_word_store_fixture"),
        address("elf_gs_dword_fixture"), address("elf_gs_dword_fixture") + 12,
        address("elf_gs_push_fixture") + 6,
        address("elf_gs_indexed_fixture") + 12};
    std::ranges::sort(sites);
    bool indirect_call_rejected = false;
    try {
        const uint64_t indirect_call_site = address("elf_gs_call_fixture");
        const Image rejected(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {},
            Image::Initialization::immediate, {},
            std::span<const uint64_t>(&indirect_call_site, 1));
    } catch (const std::runtime_error& error) {
        indirect_call_rejected = std::string_view(error.what()).find(
            "indirect guest control flow requires generation-aware dispatch") !=
            std::string_view::npos;
    }
    if (!indirect_call_rejected)
        throw std::runtime_error("Legacy ELF loader accepted an undispatched indirect GS call");
    Image::SnapshotCapture capture;
    const Image rewritten(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {}, Image::Initialization::immediate,
        {}, sites, {}, {}, Image::SyscallEncoding::original, {}, {}, true,
        std::nullopt, &capture);
    if (!capture.thunk_sites.empty() || std::ranges::any_of(capture.fixups,
            [](const auto& fixup) {
                return fixup.kind == Image::SnapshotFixupKind::kTlsLookup;
            }))
        throw std::runtime_error("ELF load eagerly materialized guest TLS thunks");
    for (const auto site : sites) {
        const auto* const original_bytes =
            static_cast<const uint8_t*>(original.MappingBase()) + site;
        const auto* const loaded_bytes =
            static_cast<const uint8_t*>(rewritten.MappingBase()) + site;
        if (std::memcmp(original_bytes, loaded_bytes, 15) != 0)
            throw std::runtime_error("ELF load modified an authoritative guest TLS instruction");
    }
    const auto load = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_load_fixture"));
    const auto store = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_store_fixture"));
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(GetProcAddress(bionic, "syscall"));
    const winand::GuestGsTranslationScope scope;
    uintptr_t values[] = {0x1234, 0xabcd};
    const auto teb = NtCurrentTeb();
    if (!load || !syscall || syscall(158, 0x1001, values) != 0 ||
        winand::guest::InvokeGuestCodeEntry(load) != values[1] || NtCurrentTeb() != teb)
        throw std::runtime_error("Translated ELF GS load did not read guest TLS");
    auto* guest_state = winand_guest_thread_state_current();
    if (!guest_state)
        throw std::runtime_error("Translated ELF GS load has no GuestThreadState");
    const auto original_gs = guest_state->guest_gs_base;
    {
        auto* caller = original.FindFunction("elf_gs_call_fixture");
        auto* target = original.FindFunction("elf_gs_call_target");
        if (!caller || !target) throw std::runtime_error("Missing static GS call fixture");
        uintptr_t slots[]{0, reinterpret_cast<uintptr_t>(target)};
        winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(slots));
        auto* entry = winand_guest_jit_call_begin(caller);
        if (!entry || entry == caller) throw std::runtime_error("Missing static GS call shadow");
        const auto return_pc = reinterpret_cast<Load>(entry)();
        winand_guest_jit_call_end();
        winand_set_guest_gs_base(original_gs);
        if (return_pc != reinterpret_cast<uintptr_t>(caller) + 8 || NtCurrentTeb() != teb)
            throw std::runtime_error("Static GS call lost the guest return PC or host GS");
    }
    uintptr_t state_only_values[]{0x4321, 0x9876};
    guest_state->guest_gs_base = reinterpret_cast<uintptr_t>(state_only_values);
    if (winand::guest::InvokeGuestCodeEntry(load) != state_only_values[1])
        throw std::runtime_error("Translated ELF GS load did not use GuestThreadState::guest_gs_base");
    winand_set_guest_gs_base(original_gs);
    if (!store || winand::guest::InvokeGuestCodeEntry(store) != values[1] ||
        winand::guest::InvokeGuestCodeEntry(load) != values[1] || NtCurrentTeb() != teb)
        throw std::runtime_error("Translated ELF GS store did not preserve the original stack pointer");
    const auto narrow = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_compare_fixture"));
    const auto wide = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_compare_wide_fixture"));
    values[1] = UINT32_MAX;
    if (!narrow || !wide ||
        winand::guest::InvokeGuestCodeEntry(narrow) != 1 ||
        winand::guest::InvokeGuestCodeEntry(wide) != 0)
        throw std::runtime_error("Translated ELF GS comparisons did not preserve operand width or flags");
    values[1] = UINT64_MAX;
    if (winand::guest::InvokeGuestCodeEntry(narrow) != 1 || winand::guest::InvokeGuestCodeEntry(wide) != 1)
        throw std::runtime_error("Translated ELF GS comparisons did not sign-extend the immediate");
    using Compare = uintptr_t (BIONIC_CALL *)(unsigned);
    const auto compare = reinterpret_cast<Compare>(rewritten.FindFunction("elf_gs_compare_register_fixture"));
    if (!compare || winand::guest::InvokeGuestCodeEntry(compare, UINT32_MAX) != 1 ||
        winand::guest::InvokeGuestCodeEntry(compare, 0) != 0)
        throw std::runtime_error("Translated ELF GS register comparison returned incorrect flags");
    const auto test = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_test_fixture"));
    if (!test || winand::guest::InvokeGuestCodeEntry(test) != 0)
        throw std::runtime_error("Translated ELF GS test lost a set bit");
    values[1] = 8;
    if (winand::guest::InvokeGuestCodeEntry(test) != 1 || values[1] != 8)
        throw std::runtime_error("Translated ELF GS test did not preserve masked result or source");
    using StoreWord = void (BIONIC_CALL *)(unsigned);
    const auto load_word = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_word_load_fixture"));
    const auto store_word = reinterpret_cast<StoreWord>(rewritten.FindFunction("elf_gs_word_store_fixture"));
    values[1] = 0x123456789abcffff;
    if (!load_word || !store_word ||
        winand::guest::InvokeGuestCodeEntry(load_word) != 0xffff)
        throw std::runtime_error("Translated ELF GS word load failed to zero-extend");
    winand::guest::InvokeGuestCodeEntry(store_word, 0xabcda123);
    if (values[1] != 0x123456789abca123 ||
        winand::guest::InvokeGuestCodeEntry(load_word) != 0xa123)
        throw std::runtime_error("Translated ELF GS word store modified adjacent bytes");
    const auto dword = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_dword_fixture"));
    if (!dword || winand::guest::InvokeGuestCodeEntry(dword) != 0x89abcdef ||
        values[1] != 0x1234567889abcdef)
        throw std::runtime_error("Translated ELF GS dword moves failed to preserve operand width");
    const auto push = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_push_fixture"));
    values[1] = 0x123456789abcdef0;
    if (!push || winand::guest::InvokeGuestCodeEntry(push) != (values[1] ^ 123))
        throw std::runtime_error("Translated ELF GS push did not preserve the value or scratch register");
    const auto indexed = reinterpret_cast<Load>(rewritten.FindFunction("elf_gs_indexed_fixture"));
    if (!indexed || winand::guest::InvokeGuestCodeEntry(indexed) != values[1])
        throw std::runtime_error("Translated ELF GS indexed load did not zero-extend the address index");
}

static void check_inline_syscall_execution(const winand::PackageFile& file) {
    using Image = winand::elf::Image;
    using Dup = int64_t (BIONIC_CALL *)(int);
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    const auto function = original.FindFunction("elf_inline_dup_fixture");
    Image::AddressInfo location{};
    if (!function || !original.DescribeAddress(function, location))
        throw std::runtime_error("Could not locate inline syscall fixture");
    const uint64_t site = reinterpret_cast<uintptr_t>(function) -
        reinterpret_cast<uintptr_t>(location.base) + 5;
    const Image rewritten(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {},
        Image::Initialization::immediate, {}, {}, {&site, 1});
    const auto duplicate = reinterpret_cast<Dup>(rewritten.FindFunction("elf_inline_dup_fixture"));
    if (!duplicate || winand::guest::InvokeGuestCodeEntry(duplicate, -1) != -9)
        throw std::runtime_error("Inline syscall did not return Linux EBADF through shadow dispatch");
    const auto fd = winand::guest::InvokeGuestCodeEntry(duplicate, 1);
    if (fd < 3)
        throw std::runtime_error("Inline syscall did not duplicate the guest descriptor");
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    using Close = int (BIONIC_CALL *)(int);
    const auto close_guest = reinterpret_cast<Close>(GetProcAddress(bionic, "close"));
    if (!close_guest || close_guest(static_cast<int>(fd)) != 0)
        throw std::runtime_error("Inline syscall did not use the guest descriptor table");

    // The admitted ELF mapping remains the original source. SYSCALL becomes
    // UD2 only in the immutable shadow emitted by the shared translator.
    auto prepared_source = std::vector<char>(file.bytes().begin(), file.bytes().end());
    constexpr char inline_sequence[] = {
        static_cast<char>(0xb8), 32, 0, 0, 0, 0x0f, 0x05, static_cast<char>(0xc3)};
    const auto prepared_site = std::search(prepared_source.begin(), prepared_source.end(),
        std::begin(inline_sequence), std::end(inline_sequence));
    if (prepared_site == prepared_source.end())
        throw std::runtime_error("Could not locate inline syscall bytes for prepared-image rejection");
    prepared_site[6] = 0x0b;
    bool prepared_source_rejected = false;
    try {
        const Image invalid(prepared_source, AdmitForTest(prepared_source), {}, {}, {}, {},
            Image::Initialization::immediate, {}, {}, {&site, 1}, {},
            Image::SyscallEncoding::prepared);
    } catch (const std::runtime_error& error) {
        prepared_source_rejected = std::string_view(error.what()).find(
            "Prepared syscall-mutated ELF images are not executable sources") != std::string_view::npos;
    }
    if (!prepared_source_rejected)
        throw std::runtime_error("ELF loader accepted a syscall-mutated prepared source image");

    const auto* const mapped_syscall =
        static_cast<const unsigned char*>(rewritten.MappingBase()) + site;
    if (mapped_syscall[0] != 0x0f || mapped_syscall[1] != 0x05)
        throw std::runtime_error("ELF loading modified authoritative inline syscall bytes");

    const auto fused_function = original.FindFunction("elf_fused_getpid_fixture");
    Image::AddressInfo fused_location{};
    if (!fused_function || !original.DescribeAddress(fused_function, fused_location))
        throw std::runtime_error("Could not locate fused syscall fixture");
    const uint64_t fused_site = reinterpret_cast<uintptr_t>(fused_function) -
        reinterpret_cast<uintptr_t>(fused_location.base);
    constexpr char fused_sequence[] = {static_cast<char>(0xb8), 39, 0, 0, 0, 0x0f, 0x05,
                                       static_cast<char>(0xc3)};
    const Image::FusedSyscallSite fused_record{fused_site, 39};
    const Image fused_image(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {},
        Image::Initialization::immediate, {}, {}, {}, {},
        Image::SyscallEncoding::original, {}, {&fused_record, 1}, false);
    const auto getpid = reinterpret_cast<long (BIONIC_CALL *)(void)>(
        fused_image.FindFunction("elf_fused_getpid_fixture"));
    const long guest_pid = getpid ? winand::guest::InvokeGuestCodeEntry(getpid) : -1;
    if (guest_pid != static_cast<long>(GetCurrentProcessId()))
        throw std::runtime_error("Fused syscall did not dispatch through its immutable shadow");
    const auto* const mapped_fused =
        static_cast<const unsigned char*>(fused_image.MappingBase()) + fused_site;
    if (std::memcmp(mapped_fused, fused_sequence, sizeof(fused_sequence) - 1) != 0)
        throw std::runtime_error("ELF loading rewrote the fused syscall source sequence");

    bool direct_rejected = false;
    try {
        const Image invalid(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {},
            Image::Initialization::immediate, {}, {}, {}, {},
            Image::SyscallEncoding::original, {}, {&fused_record, 1}, true);
    } catch (const std::runtime_error& error) {
        direct_rejected = std::string_view(error.what()).find(
            "Direct fused-syscall source rewriting is disabled") != std::string_view::npos;
    }
    if (!direct_rejected)
        throw std::runtime_error("ELF loader still accepted direct fused-syscall source rewriting");

    const auto reject_sites = [&](std::span<const uint64_t> sites) {
        try {
            const Image invalid(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {},
                Image::Initialization::immediate, {}, {}, sites);
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) == "Invalid inline guest syscall site") return;
            throw;
        }
        throw std::runtime_error("ELF loader accepted invalid inline syscall-site metadata");
    };
    const uint64_t duplicate_sites[] = {site, site};
    reject_sites(duplicate_sites);
    const uint64_t overlapping_sites[] = {site, site + 1};
    reject_sites(overlapping_sites);
    const uint64_t reversed_sites[] = {site, site - 1};
    reject_sites(reversed_sites);
    const uint64_t outside = UINT64_MAX;
    reject_sites({&outside, 1});
    const uint64_t shifted = site + 1;
    reject_sites({&shifted, 1});

    // Rejected metadata must not invalidate an already published shadow.
    if (winand::guest::InvokeGuestCodeEntry(duplicate, -1) != -9)
        throw std::runtime_error("Rejecting syscall-site metadata broke an existing shadow generation");
}

static void check_prepared_tls_without_api_lookup_rejected(const winand::PackageFile& file) {
    using Image = winand::elf::Image;
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    const auto function = original.FindFunction("elf_fs_guard_fixture");
    Image::AddressInfo location{};
    if (!function || !original.DescribeAddress(function, location))
        throw std::runtime_error("Missing unanchored TLS fixture");
    const auto address = reinterpret_cast<uintptr_t>(function) -
        reinterpret_cast<uintptr_t>(location.base);
    uint64_t end = 0;
    const auto bytes = file.bytes();
    uint64_t phoff = 0;
    uint16_t phnum = 0;
    std::memcpy(&phoff, bytes.data() + 32, sizeof(phoff));
    std::memcpy(&phnum, bytes.data() + 56, sizeof(phnum));
    for (unsigned index = 0; index < phnum; ++index) {
        Elf64_Phdr phdr;
        std::memcpy(&phdr, bytes.data() + phoff + index * sizeof(phdr), sizeof(phdr));
        if (phdr.p_type == 1 && phdr.p_memsz)
            end = std::max(end, (phdr.p_vaddr + phdr.p_memsz + 4095) & ~uint64_t{4095});
    }
    const auto instruction = std::span(
        reinterpret_cast<const unsigned char*>(function), size_t{9});
    const auto template_patch = winand::elf::BuildGuestFsLookupPatch(
        instruction, address, end, 0, winand::elf::kGuestFsBaseCtxOffset);
    Image::PreparedTlsPatch patch{};
    patch.address = address;
    patch.thunk_address = end;
    patch.fs = true;
    patch.expected_size = patch.replacement_size = 9;
    patch.thunk_size = static_cast<unsigned>(template_patch.thunk_size);
    std::copy(instruction.begin(), instruction.end(), patch.expected.begin());
    std::copy(template_patch.instruction.begin(), template_patch.instruction.end(),
              patch.replacement.begin());
    std::copy_n(template_patch.thunk.begin(), template_patch.thunk_size,
                patch.thunk.begin());
    const uint64_t site = address;
    bool rejected = false;
    try {
        const Image invalid(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {}, Image::Initialization::immediate,
            {}, {}, {}, {&site, 1}, Image::SyscallEncoding::original, {&patch, 1});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    if (!rejected)
        throw std::runtime_error("ELF loader accepted a prepared TLS thunk without API lookup metadata");
}
// Prepared FS and segment-base templates resolve GuestThreadState through the
// documented Windows TLS API, including when the inline TEB fast path is off.
static void check_prepared_tls_api_execution(const winand::PackageFile& file) {
    using Image = winand::elf::Image;
    using Load = uintptr_t (BIONIC_CALL *)();
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    uint64_t end = 0;
    {
        const auto bytes = file.bytes();
        uint64_t phoff = 0;
        uint16_t phnum = 0; // e_phnum is 16-bit at offset 56
        std::memcpy(&phoff, bytes.data() + 32, sizeof(phoff));
        std::memcpy(&phnum, bytes.data() + 56, sizeof(phnum));
        for (unsigned i = 0; i < phnum; ++i) {
            Elf64_Phdr phdr;
            std::memcpy(&phdr, bytes.data() + phoff + i * sizeof(phdr), sizeof(phdr));
            if (phdr.p_type == 1 && phdr.p_memsz)
                end = std::max(end, (phdr.p_vaddr + phdr.p_memsz + 4095) & ~uint64_t{4095});
        }
    }
    const auto make_fs_patch = [&](const char* name, uint64_t target) {
        const auto function = original.FindFunction(name);
        Image::AddressInfo location{};
        if (!function || !original.DescribeAddress(function, location))
            throw std::runtime_error("Missing prepared FS fixture");
        const auto instruction_address = reinterpret_cast<uintptr_t>(function) -
            reinterpret_cast<uintptr_t>(location.base);
        const auto emitted = winand::elf::BuildGuestFsLookupPatch(
            {static_cast<const unsigned char*>(function), 9}, instruction_address,
            target, 0, winand::elf::kGuestFsBaseCtxOffset);
        Image::PreparedTlsPatch patch{};
        patch.address = instruction_address;
        patch.thunk_address = target;
        patch.fs = true;
        patch.api_lookup = true;
        patch.helper_offset = static_cast<unsigned>(emitted.helper_fixup);
        patch.expected_size = 9;
        patch.replacement_size = 9;
        patch.expected = {};
        std::memcpy(patch.expected.data(), function, patch.expected_size);
        std::copy_n(emitted.instruction.begin(), patch.replacement_size,
                    patch.replacement.begin());
        patch.thunk = emitted.thunk;
        patch.thunk_size = static_cast<unsigned>(emitted.thunk_size);
        return patch;
    };
    const auto make_segment_base_patch = [&](const char* name, uint64_t instruction_offset,
                                             winand::guest::GuestSegmentBaseOperation operation,
                                             uint64_t target) {
        const auto function = original.FindFunction(name);
        Image::AddressInfo location{};
        if (!function || !original.DescribeAddress(function, location))
            throw std::runtime_error("Missing segment-base fixture");
        Image::PreparedTlsPatch patch{};
        patch.address = reinterpret_cast<uintptr_t>(function) -
            reinterpret_cast<uintptr_t>(location.base) + instruction_offset;
        patch.thunk_address = target;
        patch.fs = operation == winand::guest::GuestSegmentBaseOperation::write_fs ||
                   operation == winand::guest::GuestSegmentBaseOperation::read_fs;
        patch.api_lookup = true;
        patch.segment_base = true;
        patch.expected_size = patch.replacement_size = 5;
        std::memcpy(patch.expected.data(),
                    static_cast<const unsigned char*>(function) + instruction_offset, 5);
        winand::guest::GuestSegmentBasePatch emitted{};
        if (!winand::guest::EmitGuestSegmentBasePatch(operation, 0, 64, 5,
                patch.address, target, 0, emitted))
            throw std::runtime_error("Could not emit segment-base execution fixture");
        patch.replacement = emitted.replacement;
        patch.thunk = emitted.thunk;
        patch.thunk_size = emitted.thunk_size;
        patch.helper_offset = emitted.helper_fixup;
        return patch;
    };
    Image::PreparedTlsPatch patches[]{
        make_segment_base_patch("elf_segment_base_roundtrip_fixture", 10,
            winand::guest::GuestSegmentBaseOperation::write_gs, end),
        make_segment_base_patch("elf_segment_base_roundtrip_fixture", 15,
            winand::guest::GuestSegmentBaseOperation::read_gs, end + 256),
        make_fs_patch("elf_fs_guard_fixture", end + 512),
        make_segment_base_patch("elf_fs_base_roundtrip_fixture", 10,
            winand::guest::GuestSegmentBaseOperation::write_fs, end + 768),
        make_segment_base_patch("elf_fs_base_roundtrip_fixture", 15,
            winand::guest::GuestSegmentBaseOperation::read_fs, end + 1024)};
    const uint64_t gs_sites[]{patches[0].address, patches[1].address};
    const uint64_t fs_sites[]{patches[2].address, patches[3].address, patches[4].address};
    auto malformed_patches = std::array{patches[0], patches[1], patches[2], patches[3], patches[4]};
    malformed_patches[4].expected_size = 16;
    bool malformed_length_rejected = false;
    try {
        const Image invalid(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {}, Image::Initialization::immediate,
            {}, gs_sites, {}, fs_sites, Image::SyscallEncoding::original,
            malformed_patches);
    } catch (const std::runtime_error&) {
        malformed_length_rejected = true;
    }
    if (!malformed_length_rejected)
        throw std::runtime_error("ELF loader accepted an oversized prepared TLS instruction");
    const Image translated(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {}, Image::Initialization::immediate,
        {}, gs_sites, {}, fs_sites, Image::SyscallEncoding::original, patches);
    for (const auto& patch : patches) {
        if (std::memcmp(static_cast<const unsigned char*>(translated.MappingBase()) +
                patch.address, patch.expected.data(), patch.expected_size) != 0)
            throw std::runtime_error("Prepared TLS plan modified the mapped guest source bytes");
    }
    const auto guard = reinterpret_cast<Load>(translated.FindFunction("elf_fs_guard_fixture"));
    const auto segment_base = reinterpret_cast<Load>(
        translated.FindFunction("elf_segment_base_roundtrip_fixture"));
    const auto fs_segment_base = reinterpret_cast<Load>(
        translated.FindFunction("elf_fs_base_roundtrip_fixture"));
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    using Syscall = int64_t (BIONIC_CALL *)(int64_t, ...);
    const auto syscall = reinterpret_cast<Syscall>(GetProcAddress(bionic, "syscall"));
    {
        const winand::GuestGsTranslationScope scope;
        if (!syscall) throw std::runtime_error("Guest arch_prctl bridge is unavailable");
        uint64_t host_fs_before = 0, host_gs_before = 0;
        const bool can_read_host_bases =
            try_read_host_segment_bases(&host_fs_before, &host_gs_before);
        const auto* host_teb = NtCurrentTeb();
        const auto host_thread_id = GetCurrentThreadId();
        auto* guest_state = winand_guest_thread_state_current();
        const auto old_gs = guest_state->guest_gs_base;
        const auto old_generation = winand_guest_thread_state_gs_generation();
        constexpr uintptr_t expected_base = 0x123456789abcdef0ULL;
        if (!segment_base || winand::guest::InvokeGuestCodeEntry(segment_base) != expected_base ||
            guest_state->guest_gs_base != expected_base ||
            winand_guest_thread_state_gs_generation() != old_generation + 1)
            throw std::runtime_error("Prepared WRGSBASE/RDGSBASE did not use guest state");
        if (NtCurrentTeb() != host_teb || GetCurrentThreadId() != host_thread_id)
            throw std::runtime_error("Prepared guest code changed Windows thread state");
        const auto old_fs = guest_state->guest_fs_base;
        const auto old_fs_generation = guest_state->guest_fs_generation;
        if (!fs_segment_base || winand::guest::InvokeGuestCodeEntry(fs_segment_base) != expected_base ||
            guest_state->guest_fs_base != expected_base ||
            guest_state->guest_fs_generation != old_fs_generation + 1)
            throw std::runtime_error("Prepared WRFSBASE/RDFSBASE did not use guest state");
        winand_set_guest_fs_base(old_fs);
        if (can_read_host_bases) {
            uint64_t host_fs_after = 0, host_gs_after = 0;
            if (!try_read_host_segment_bases(&host_fs_after, &host_gs_after) ||
                host_fs_after != host_fs_before || host_gs_after != host_gs_before)
                throw std::runtime_error("Prepared WRGSBASE changed a host segment base");
        }
        winand_set_guest_gs_base(old_gs);
    }
    {
        const winand::GuestFsScope scope;
        if (!guard || !scope.active() || !winand::guest::InvokeGuestCodeEntry(guard))
            throw std::runtime_error("API-backed prepared FS template did not read guest TLS");
        const auto expected = winand::guest::InvokeGuestCodeEntry(guard);
        clear_fs_base();
        if (winand::guest::InvokeGuestCodeEntry(guard) != expected)
            throw std::runtime_error("Anchor FS template lost guest TLS after a callback");
    }
}

static void check_guest_fs_patch_execution(const winand::PackageFile& file) {
    check_prepared_tls_without_api_lookup_rejected(file);
    check_prepared_tls_api_execution(file);
    using Image = winand::elf::Image;
    using Load = uintptr_t (BIONIC_CALL *)();
    const Image original(file.bytes(), AdmitForTest(file.bytes()));
    const auto address = [&](const char* name) {
        const auto function = original.FindFunction(name);
        Image::AddressInfo location{};
        if (!function || !original.DescribeAddress(function, location))
            throw std::runtime_error("Could not locate guest FS fixture");
        return reinterpret_cast<uintptr_t>(function) - reinterpret_cast<uintptr_t>(location.base);
    };
    const auto guard_site = address("elf_fs_guard_fixture");
    uint64_t sites[] = {guard_site, address("elf_fs_self_fixture"),
        address("elf_fs_extended_fixture") + 3};
    std::ranges::sort(sites);
    const Image translated(file.bytes(), AdmitForTest(file.bytes()), {}, {}, {}, {}, Image::Initialization::immediate,
        {}, {}, {}, sites);
    const auto guard = reinterpret_cast<Load>(translated.FindFunction("elf_fs_guard_fixture"));
    const auto self = reinterpret_cast<Load>(translated.FindFunction("elf_fs_self_fixture"));
    const auto extended = reinterpret_cast<Load>(translated.FindFunction("elf_fs_extended_fixture"));
    if (!guard || !self || !extended) throw std::runtime_error("Missing guest FS fixture");
    const auto check = [&]() -> uintptr_t {
        const winand::GuestFsScope scope;
        if (!scope.active()) return 0;
        const auto expected = winand::guest::InvokeGuestCodeEntry(self);
        const auto canary = winand::guest::InvokeGuestCodeEntry(guard);
        if (!expected || !canary || reinterpret_cast<const uintptr_t*>(expected)[5] != canary)
            return 0;
        // Verify the guest TLS state survives a native callback boundary.
        clear_fs_base();
        if (winand::guest::InvokeGuestCodeEntry(self) != expected ||
            winand::guest::InvokeGuestCodeEntry(guard) != canary ||
            winand::guest::InvokeGuestCodeEntry(extended) != canary)
            return 0;
        return expected;
    };
    const auto first = check();
    uintptr_t other = 0;
    std::thread worker([&] { other = check(); });
    worker.join();
    if (!first || !other || first == other || first != check())
        throw std::runtime_error("Translated guest FS load lost TLS isolation or flags");
    // The mapped guest image remains byte-for-byte authoritative; the shared
    // translator installs the FS thunk only in its executable shadow.
    const auto* const original_guard =
        static_cast<const unsigned char*>(original.MappingBase()) + guard_site;
    const auto* const loaded_guard =
        static_cast<const unsigned char*>(translated.MappingBase()) + guard_site;
    if (std::memcmp(original_guard, loaded_guard, 9) != 0)
        throw std::runtime_error("ELF load rewrote the original guest FS instruction");

}

void check_fips_integrity();
int RunPreparationTests(wchar_t** argv);

int wmain(int argc, wchar_t** argv) {
    // This executable also serves as an intentionally failing objdump fixture
    // when copied under the decoder fixture name by RunPreparationTests.
    if (argc >= 2 && std::filesystem::path(argv[0]).filename() == L"failing-objdump.exe") {
        if (std::wstring_view(argv[1]) == L"--version") {
            std::cout << "WinAnd failing decoder fixture\n";
            return 0;
        }
        std::cerr << "Intentional decoder failure\n";
        return 1;
    }
    if (argc == 6 && std::wstring_view(argv[1]) == L"--preparation")
        return RunPreparationTests(argv);
    if (argc == 3 && std::wstring_view(argv[1]) == L"--image-lifetime") {
        try {
            const winand::PackageFile dependency(argv[2]);
            check_image_mapping_lifetime(dependency);
            check_thread_destructors_pin_guest_image(dependency);
            check_pthread_destructor_pins_guest_image(dependency);
            check_deferred_initializers(dependency);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--stripped-code-ranges") {
        try {
            if (!SetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", L"1"))
                throw std::runtime_error("Cannot force documented TLS API for stripped ELF test");
            check_stripped_code_ranges(argv[2]);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
        return 0;
    }
    if (argc == 4 && std::wstring_view(argv[1]) == L"--bundle-round-trip") {
        try {
            if (!SetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", L"1"))
                throw std::runtime_error("Cannot force documented TLS API for bundle tests");
            const winand::PackageFile main_file(argv[2]);
            const winand::PackageFile dependency_file(argv[3]);
            check_bundle_round_trip(main_file, dependency_file);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
        return 0;
    }
    if (argc != 4 && argc != 6 && argc != 7)
        return 1;
    try {
        if (!SetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", L"1"))
            throw std::runtime_error("Cannot force documented TLS API for ELF tests");
        // Arrange
        const winand::PackageFile file(argv[1]);
        check_missing_import_audit(file);
        const winand::PackageFile dependency_file(argv[2]);
        check_process_entry(argv[3]);
        check_code_source_immutability(dependency_file);
        check_guest_gs_patch_execution(dependency_file);
        check_guest_fs_patch_execution(dependency_file);
        check_inline_syscall_execution(dependency_file);
        check_image_mapping_lifetime(dependency_file);
        check_thread_destructors_pin_guest_image(dependency_file);
        check_pthread_destructor_pins_guest_image(dependency_file);
        check_dynamic_linker(dependency_file);
        check_android_dlopen_ext();
        check_android_system_namespace();
        check_program_header_iteration(dependency_file);
        check_deferred_initializers(dependency_file);
        check_parallel_image_mapping(dependency_file);
        std::unique_ptr<winand::elf::Image> dependency;
        const auto fs_sites = fixture_fs_sites(file, dependency_file);
        const winand::elf::Image module(file.bytes(), AdmitForTest(file.bytes()),
            [&](std::string_view name) { return dependency->FindSymbol(name); },
            [&](std::string_view name) {
                if (name != "elf_dependency.so" || dependency)
                    throw std::runtime_error("Unexpected ELF dependency");
                dependency = std::make_unique<winand::elf::Image>(dependency_file.bytes(),
                    AdmitForTest(dependency_file.bytes()));
            }, {}, {}, winand::elf::Image::Initialization::immediate,
            [&](std::string_view name) { return dependency->FindTlsSymbol(name); },
            {}, {}, fs_sites);
        using Answer = int (__attribute__((sysv_abi)) *)(int, int);
        const auto answer = reinterpret_cast<Answer>(module.FindFunction("fixture_answer"));

        // Act
        const auto result = answer ? answer(3, 5) : 0;
        bool truncated_rejected = false;
        try {
            const winand::elf::Image invalid(file.bytes().first(24), {});
        } catch (const std::runtime_error&) {
            truncated_rejected = true;
        }

        // Assert
        if (result != 42 || module.FindFunction("absent") || !truncated_rejected)
            throw std::runtime_error("ELF handoff, relocation, or rejection failed");
        check_fips_integrity();
        check_dynamic_tls(module);
        check_imported_dynamic_tls(module);
        check_guest_exception_bridge(module);
        check_initializers(module);
        check_stack_guard_after_guest_callback(module);
        check_bundle_round_trip(file, dependency_file);
        if (argc == 7) check_guest_cpp_unwind(argv[4], argv[5], argv[6]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
