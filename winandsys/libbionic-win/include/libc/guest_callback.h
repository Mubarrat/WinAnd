#pragma once

#include <Windows.h>

#include "libc/guest_code_identity.h"
#include "libc/link.h"

// Invoke callbacks that may be guest-owned through the generation-aware WUGE
// dispatcher. Native adapter callbacks retain their ordinary host call path.
// These helpers deliberately keep SEH scopes free of C++ objects: Windows
// structured exceptions bypass ordinary C++ destructors and must explicitly
// unwind only the leases acquired by this callback boundary. C++ exceptions
// must continue searching so normal language-level unwinding is preserved.
inline LONG winand_guest_callback_exception_filter(DWORD code) noexcept {
    constexpr DWORD kCppException = 0xe06d7363;
    return code == kCppException ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
}

template <typename Callback>
inline void* winand_invoke_guest_thread_start(
        Callback callback, void* argument) noexcept {
    if (!callback) return nullptr;
    if (!winand_is_guest_code_range(reinterpret_cast<uintptr_t>(callback), 1))
        return callback(argument);

    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return nullptr;

    void* result = nullptr;
    __try {
        result = reinterpret_cast<Callback>(shadow)(argument);
        winand_guest_jit_call_end();
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return result;
}

inline bool winand_invoke_guest_destructor(
        void (BIONIC_CALL *callback)(void*), void* argument) noexcept {
    if (!callback) return false;
    if (!winand_is_guest_code_range(reinterpret_cast<uintptr_t>(callback), 1)) {
        callback(argument);
        return true;
    }

    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return false;

    __try {
        reinterpret_cast<void (BIONIC_CALL *)(void*)>(shadow)(argument);
        winand_guest_jit_call_end();
        return true;
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
        return false;
    }
}


inline int winand_invoke_guest_phdr_callback(
        winand_phdr_callback callback, dl_phdr_info* info,
        size_t size, void* data) noexcept {
    if (!callback) return -1;
    if (!winand_is_guest_code_range(reinterpret_cast<uintptr_t>(callback), 1))
        return callback(info, size, data);

    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return -1;

    int result = -1;
    __try {
        result = reinterpret_cast<winand_phdr_callback>(shadow)(info, size, data);
        winand_guest_jit_call_end();
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return result;
}
