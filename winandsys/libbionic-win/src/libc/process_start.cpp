#include "libc/process_start.h"

#include <Windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstddef>

extern "C" {
extern char** bionic_environ;
[[noreturn]] BIONIC_CALL void bionic_process_exit(int status);
}

namespace {

[[noreturn]] void InvalidStartState() {
    constexpr char message[] = "WinAnd Bionic rejected malformed ELF startup arguments.\n";
    ::OutputDebugStringA(message);
    ::TerminateProcess(::GetCurrentProcess(), 127);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

} // namespace

extern "C" BIONIC_API __attribute__((noreturn)) void __libc_init(
    void* raw_args, void*, bionic_process_main main_function, const void*) {
    if (!raw_args || !main_function) InvalidStartState();

    auto* words = static_cast<std::uintptr_t*>(raw_args);
    const auto argc_word = words[0];
    if (argc_word > 4096) InvalidStartState();
    const auto argc = static_cast<int>(argc_word);
    auto** argv = reinterpret_cast<char**>(words + 1);
    if (argv[argc] != nullptr) InvalidStartState();
    auto** envp = argv + argc + 1;
    bool terminated = false;
    for (std::size_t count = 0; count <= 32768; ++count) {
        if (!envp[count]) {
            terminated = true;
            break;
        }
    }
    if (!terminated) InvalidStartState();

    bionic_environ = envp;
    bionic_process_exit(main_function(argc, argv, envp));
}
