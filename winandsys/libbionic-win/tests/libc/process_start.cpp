#include "libc/process_start.h"

#include <Windows.h>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int BIONIC_CALL FixtureMain(int argc, char** argv, char** envp) {
    if (argc != 3 || !argv || std::string_view(argv[1]) != "first" ||
        std::string_view(argv[2]) != "second" || !envp ||
        std::string_view(envp[0]) != "WINAND_PROCESS_TEST=ok")
        return 91;
    return 73;
}

int Child() {
    std::vector<char> arg0{'d', 'e', 'x', '2', 'o', 'a', 't', '\0'};
    std::vector<char> arg1{'f', 'i', 'r', 's', 't', '\0'};
    std::vector<char> arg2{'s', 'e', 'c', 'o', 'n', 'd', '\0'};
    std::vector<char> environment{'W', 'I', 'N', 'A', 'N', 'D', '_', 'P', 'R', 'O', 'C', 'E', 'S', 'S',
                                  '_', 'T', 'E', 'S', 'T', '=', 'o', 'k', '\0'};
    char* argv[]{arg0.data(), arg1.data(), arg2.data(), nullptr};
    char* envp[]{environment.data(), nullptr};
    std::uintptr_t stack[]{3, reinterpret_cast<std::uintptr_t>(argv[0]),
        reinterpret_cast<std::uintptr_t>(argv[1]), reinterpret_cast<std::uintptr_t>(argv[2]), 0,
        reinterpret_cast<std::uintptr_t>(envp[0]), 0, 0, 0};
    __libc_init(stack, nullptr, &FixtureMain, nullptr);
}

void StartupCallsMainWithKernelArgumentsAndExitsWithItsStatus() {
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(),
                                            static_cast<DWORD>(executable.size()));
    Require(length && length < executable.size(), "Cannot resolve process-start test executable");
    executable.resize(length);
    std::wstring command = L"\"" + executable + L"\" --child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    Require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                           CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process) != FALSE,
        "Cannot start process-start test child");
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD status = 0;
    const bool read = GetExitCodeProcess(process.hProcess, &status) != FALSE;
    CloseHandle(process.hProcess);
    Require(read && status == 73, "Guest __libc_init did not return main's exit status");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--child") return Child();
    try {
        StartupCallsMainWithKernelArgumentsAndExitsWithItsStatus();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
