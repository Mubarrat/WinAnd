#include "guest_process_start.h"
#include "elf_image.h"
#include "package_file.h"
#include "prepared_tls_plan.h"
#include "guest_execution_admission_test_helpers.h"

#include <Windows.h>
#include <immintrin.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>
#include <filesystem>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

extern "C" int winand_test_host_thread_id() {
    return static_cast<int>(GetCurrentThreadId());
}

__attribute__((target("fsgsbase")))
extern "C" unsigned long long winand_test_host_fs_base() noexcept {
    __try {
        return _readfsbase_u64();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return UINT64_MAX;
    }
}

__attribute__((target("fsgsbase")))
extern "C" unsigned long long winand_test_host_gs_base() noexcept {
    __try {
        return _readgsbase_u64();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return UINT64_MAX;
    }
}

std::uintptr_t ReadWord(const std::uintptr_t* stack, std::size_t index) {
    return stack[index];
}

void BuildsLinuxInitialStackWithBoundedArgsEnvironmentAndAuxv() {
    std::vector<std::byte> memory(64 * 1024);
    const std::vector<std::string> arguments{"/apex/com.android.art/bin/dex2oat64",
        "--compiler-filter=speed-profile", "--dex-file=/data/app/base.apk"};
    const std::vector<std::string> environment{"ANDROID_ROOT=/system", "ANDROID_DATA=/data"};
    const winand::runtime::GuestElfEntryInfo image{
        0x70001000, 0x70000040, 56, 11, "/apex/com.android.art/bin/dex2oat64"};
    const auto initial = winand::runtime::BuildGuestInitialStack(memory, arguments, environment, image);
    Require(initial != nullptr, "Initial stack builder returned null");
    Require(reinterpret_cast<std::uintptr_t>(initial) % 16 == 0,
        "Initial stack is not 16-byte aligned");

    const auto* words = static_cast<const std::uintptr_t*>(initial);
    Require(ReadWord(words, 0) == arguments.size(), "Initial argc is incorrect");
    char* const* argv = reinterpret_cast<char* const*>(words + 1);
    Require(std::string(argv[0]) == arguments[0] && std::string(argv[2]) == arguments[2] &&
            argv[3] == nullptr, "Initial argv is malformed");
    char* const* envp = argv + arguments.size() + 1;
    Require(std::string(envp[0]) == environment[0] && std::string(envp[1]) == environment[1] &&
            envp[2] == nullptr, "Initial envp is malformed");

    const auto auxv = reinterpret_cast<const winand::runtime::GuestAuxv*>(envp + environment.size() + 1);
    bool saw_entry = false;
    bool saw_phdr = false;
    bool saw_random = false;
    bool terminated = false;
    const auto aux_type = [](winand::runtime::GuestAuxvType type) {
        return static_cast<std::uintptr_t>(type);
    };
    for (std::size_t index = 0; index < 32; ++index) {
        if (auxv[index].type == aux_type(winand::runtime::GuestAuxvType::null_value)) {
            terminated = true;
            break;
        }
        if (auxv[index].type == aux_type(winand::runtime::GuestAuxvType::entry))
            saw_entry = auxv[index].value == image.entry_point;
        if (auxv[index].type == aux_type(winand::runtime::GuestAuxvType::program_headers))
            saw_phdr = auxv[index].value == image.program_headers;
        if (auxv[index].type == aux_type(winand::runtime::GuestAuxvType::random_bytes))
            saw_random = auxv[index].value != 0;
    }
    Require(terminated && saw_entry && saw_phdr && saw_random,
        "Initial auxiliary vector is missing required process fields");
}

void RejectsMissingArgumentsAndInvalidElfMetadata() {
    std::array<std::byte, 1024> memory{};
    const std::vector<std::string> no_arguments;
    const std::vector<std::string> environment;
    const winand::runtime::GuestElfEntryInfo image{1, 2, 56, 11, "/guest"};
    bool missing_arguments_rejected = false;
    try {
        (void)winand::runtime::BuildGuestInitialStack(memory, no_arguments, environment, image);
    } catch (const std::runtime_error&) {
        missing_arguments_rejected = true;
    }
    Require(missing_arguments_rejected, "Empty argv was accepted");

    const std::vector<std::string> arguments{"/guest"};
    auto invalid = image;
    invalid.entry_point = 0;
    bool invalid_image_rejected = false;
    try {
        (void)winand::runtime::BuildGuestInitialStack(memory, arguments, environment, invalid);
    } catch (const std::runtime_error&) {
        invalid_image_rejected = true;
    }
    Require(invalid_image_rejected, "Missing ELF entry point was accepted");
}

void ExecutesGuestProcessInChild(const std::filesystem::path& executable,
                                 const std::filesystem::path& tls_plan) {
    std::wstring self(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
    if (!length || length >= self.size()) throw std::runtime_error("Cannot resolve test executable path");
    self.resize(length);
    std::wstring command = L"\"" + self + L"\" --child \"" + executable.native() +
        L"\" \"" + tls_plan.native() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Could not create isolated guest process test child");
    CloseHandle(process.hThread);
    const auto wait = WaitForSingleObject(process.hProcess, 15000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 124);
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hProcess);
        throw std::runtime_error("Guest process child timed out");
    }
    DWORD status = 0;
    const bool got_status = GetExitCodeProcess(process.hProcess, &status) != FALSE;
    CloseHandle(process.hProcess);
    if (!got_status || status != 73)
        throw std::runtime_error("Guest process child returned unexpected status " +
            std::to_string(got_status ? status : GetLastError()));
}

int RunGuestChild(const std::filesystem::path& executable,
                  const std::filesystem::path& tls_plan_path) {
    try {
        const auto bionic = LoadLibraryW(L"libbionic-win.dll");
        if (!bionic) return 120;
        winand::PackageFile file(executable);
        winand::PackageFile tls_plan_file(tls_plan_path);
        const auto tls_plan = winand::runtime::ParsePackedTlsPlan(
            tls_plan_file.bytes(), file.bytes());
        auto syscall_plan_path = executable;
        syscall_plan_path += L".winand-syscalls.bin";
        winand::PackageFile syscall_plan_file(syscall_plan_path);
        auto syscall_image_path = executable;
        syscall_image_path += L".winand-syscalls.elf";
        std::optional<winand::PackageFile> translated_syscall_image;
        if (std::filesystem::exists(syscall_image_path))
            translated_syscall_image.emplace(syscall_image_path);
        const auto translated_bytes = translated_syscall_image
            ? std::optional<std::span<const char>>(translated_syscall_image->bytes())
            : std::nullopt;
        const auto executable_bytes = translated_syscall_image
            ? translated_syscall_image->bytes() : file.bytes();
        auto admission = winand::runtime::test::CreateAdmission(
            file.bytes(), tls_plan_file.bytes(), syscall_plan_file.bytes(),
            translated_bytes, executable_bytes);
        winand::elf::Image image(executable_bytes, std::move(admission),
            [bionic](std::string_view name) -> void* {
                if (name == "__libc_init")
                    return reinterpret_cast<void*>(GetProcAddress(bionic, "__libc_init"));
                if (name == "winand_test_host_thread_id")
                    return reinterpret_cast<void*>(&winand_test_host_thread_id);
                if (name == "winand_test_host_fs_base")
                    return reinterpret_cast<void*>(&winand_test_host_fs_base);
                if (name == "winand_test_host_gs_base")
                    return reinterpret_cast<void*>(&winand_test_host_gs_base);
                return nullptr;
            },
            [](std::string_view name) {
                if (name != "libc.so") throw std::runtime_error("Unexpected fixture dependency");
            }, "/system/bin/guest-process-fixture", {},
            winand::elf::Image::Initialization::deferred, {}, {},
            tls_plan.gs_sites, tls_plan.syscall_sites, tls_plan.fs_sites,
            winand::elf::Image::SyscallEncoding::original, tls_plan.patches);
        image.Initialize();
        std::wstring error;
        std::vector<std::string> arguments{"/system/bin/guest-process-fixture"};
        for (int index = 0; index < 16; ++index)
            arguments.push_back("--fixture-argument-" + std::to_string(index) + "=" +
                                std::string(96, static_cast<char>('a' + index % 26)));
        std::vector<std::string> environment{"WINAND_TEST=1"};
        for (int index = 0; index < 8; ++index)
            environment.push_back("WINAND_TEST_VALUE_" + std::to_string(index) + "=" +
                                  std::string(96, static_cast<char>('A' + index % 26)));
        const bool returned = winand::runtime::RunGuestElfProcess(image,
            arguments, environment,
            "/system/bin/guest-process-fixture", error);
        if (!returned) return 121;
        return 122;
    } catch (const std::exception& error) {
        std::cerr << "Guest process child setup failed: " << error.what() << '\n';
        return 123;
    } catch (...) {
        return 123;
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && std::wstring_view(argv[1]) == L"--child")
        return RunGuestChild(argv[2], argv[3]);
    if (argc == 4 && std::wstring_view(argv[1]) == L"--execute") {
        try {
            ExecutesGuestProcessInChild(argv[2], argv[3]);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    try {
        BuildsLinuxInitialStackWithBoundedArgsEnvironmentAndAuxv();
        RejectsMissingArgumentsAndInvalidElfMetadata();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
