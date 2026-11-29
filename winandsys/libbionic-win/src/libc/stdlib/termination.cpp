#include <intrin.h>
#include <Windows.h>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "export.h"
#include "libdl/dlfcn.h"

extern "C" BIONIC_API void __cxa_finalize(void*);

namespace {
SRWLOCK message_lock = SRWLOCK_INIT;
char abort_message[4096];
}

extern "C" BIONIC_API void android_set_abort_message(const char* message) {
    if (!message) return;
    AcquireSRWLockExclusive(&message_lock);
    if (!abort_message[0]) {
        const auto length = strnlen(message, sizeof(abort_message) - 1);
        std::memcpy(abort_message, message, length);
        abort_message[length] = '\0';
    }
    ReleaseSRWLockExclusive(&message_lock);
}

extern "C" [[noreturn]] BIONIC_CALL void bionic_abort() {
    if (GetEnvironmentVariableW(L"WINAND_ART_VM_PROBE", nullptr, 0)) {
        const auto caller = _ReturnAddress();
        Dl_info info{};
        if (dladdr(caller, &info) && info.dli_fbase) {
            const auto offset = reinterpret_cast<uintptr_t>(caller) -
                reinterpret_cast<uintptr_t>(info.dli_fbase);
            std::fprintf(stderr, "Guest abort caller: %s+0x%llx (%s)\n",
                info.dli_fname ? info.dli_fname : "(unknown image)",
                static_cast<unsigned long long>(offset),
                info.dli_sname ? info.dli_sname : "unknown symbol");
        } else {
            std::fprintf(stderr, "Guest abort caller: %p\n", caller);
        }
    }
    if (TryAcquireSRWLockShared(&message_lock)) {
        if (abort_message[0]) {
            OutputDebugStringA(abort_message);
            std::fputs(abort_message, stderr);
            std::fputc('\n', stderr);
        }
        ReleaseSRWLockShared(&message_lock);
    }
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 134);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

extern "C" [[noreturn]] BIONIC_CALL void bionic_immediate_exit(int status) {
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(status) & 0xff);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

extern "C" [[noreturn]] BIONIC_CALL void bionic_exit(int status) {
    __cxa_finalize(nullptr);
    std::exit(status & 0xff);
}
