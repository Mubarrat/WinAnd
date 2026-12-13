#include <intrin.h>
#include <Windows.h>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cstdint>

#include "export.h"
#include "libdl/dlfcn.h"
#include "libc/tls.h"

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
    winand_restore_native_fs_for_exit();
    std::exit(status & 0xff);
}

extern "C" [[noreturn]] BIONIC_CALL void bionic_process_exit(int status) {
    __cxa_finalize(nullptr);
    winand_restore_native_fs_for_exit();
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(status) & 0xff);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
