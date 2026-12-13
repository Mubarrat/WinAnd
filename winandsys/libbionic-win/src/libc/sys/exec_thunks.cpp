#include <cstdint>
#include <vector>

#include "export.h"

// Variadic exec cores. The asm entries below spill the GP registers to a
// frame and pass (path, saved_area, stack_args) to fixed C cores that walk
// pointers until NULL (or envp for execle). This mirrors format_entry.cpp.

extern "C" BIONIC_CALL int bionic_execve_core(const char* path, char* const argv[], char* const envp[]);
extern "C" BIONIC_CALL int execvp(const char* file, char* const argv[]); // defined in process.cpp

namespace {

using RegisterArea = uint64_t[6]; // rsi,rdx,rcx,r8,r9 link slot (see thunk)

int collect_and_exec(const char* path, const uint64_t* saved, const uint64_t* stack_args, bool execle) {
    std::vector<char*> argv;
    // Guest varargs start after the fixed path arg: saved[0]=rsi is arg0.
    size_t index = 0;
    auto next_arg = [&]() -> char* {
        if (index < 5) return reinterpret_cast<char*>(saved[index++]);
        return reinterpret_cast<char*>(stack_args[index++ - 5]);
    };
    for (;;) {
        char* entry = next_arg();
        if (!entry) break;
        argv.push_back(entry);
        if (argv.size() > 4096) break;
    }
    argv.push_back(nullptr);
    char* const* envp = nullptr;
    if (execle) envp = reinterpret_cast<char* const*>(next_arg());
    return bionic_execve_core(path, argv.data(), envp);
}

int collect_and_execp(const char* file, const uint64_t* saved, const uint64_t* stack_args) {
    std::vector<char*> argv;
    size_t index = 0;
    auto next_arg = [&]() -> char* {
        if (index < 5) return reinterpret_cast<char*>(saved[index++]);
        return reinterpret_cast<char*>(stack_args[index++ - 5]);
    };
    for (;;) {
        char* entry = next_arg();
        if (!entry) break;
        argv.push_back(entry);
        if (argv.size() > 4096) break;
    }
    argv.push_back(nullptr);
    return execvp(file, argv.data());
}

} // namespace

extern "C" BIONIC_CALL int bionic___execl_core(const char* path, const uint64_t* saved, const uint64_t* stack_args) {
    return collect_and_exec(path, saved, stack_args, false);
}
extern "C" BIONIC_CALL int bionic___execlp_core(const char* file, const uint64_t* saved, const uint64_t* stack_args) {
    return collect_and_execp(file, saved, stack_args);
}
extern "C" BIONIC_CALL int bionic___execle_core(const char* path, const uint64_t* saved, const uint64_t* stack_args) {
    return collect_and_exec(path, saved, stack_args, true);
}

__asm__(R"(
    .att_syntax
    .text
    .macro exec_entry name, target
    .globl \name
    .p2align 4
    .seh_proc \name
\name:
    subq $56, %rsp
    .seh_stackalloc 56
    .seh_endprologue
    movq %rsi, 0(%rsp)
    movq %rdx, 8(%rsp)
    movq %rcx, 16(%rsp)
    movq %r8, 24(%rsp)
    movq %r9, 32(%rsp)
    leaq 56(%rsp), %rdx
    leaq 0(%rsp), %rsi
    callq \target
    addq $56, %rsp
    retq
    .seh_endproc
    .endm

    exec_entry bionic_execl, bionic___execl_core
    exec_entry bionic_execlp, bionic___execlp_core
    exec_entry bionic_execle, bionic___execle_core
    .intel_syntax noprefix
)");
