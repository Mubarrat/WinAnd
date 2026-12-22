#pragma once

#include <Windows.h>

#include "libc/guest_code_identity.h"
#include "libc/link.h"

#include <type_traits>
#include <utility>

// Invoke callbacks that may be guest-owned through the generation-aware WUGE
// dispatcher. Unregistered native callbacks retain their ordinary host call
// path; exact ELF-imported native targets use a module-pinned host-call frame.
// These helpers deliberately keep SEH scopes free of C++ objects: Windows
// structured exceptions bypass ordinary C++ destructors and must explicitly
// unwind only the leases acquired by this callback boundary. C++ exceptions
// must continue searching so normal language-level unwinding is preserved.
inline LONG winand_guest_callback_exception_filter(DWORD code) noexcept {
    constexpr DWORD kCppException = 0xe06d7363;
    return code == kCppException ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER;
}

// Keep C++ exception unwinding separate from the SEH boundary below. This
// helper owns the normal-return/C++-exception release; the outer __except
// boundary handles SEH, which bypasses ordinary C++ destructors.
template <typename Callback, typename... Args>
inline auto winand_invoke_guest_shadow_callback(void* shadow, Args... args)
        -> std::invoke_result_t<Callback, Args...> {
    struct LeaseEnd final {
        ~LeaseEnd() noexcept { winand_guest_jit_call_end(); }
    } lease_end;
    if constexpr (std::is_void_v<std::invoke_result_t<Callback, Args...>>) {
        reinterpret_cast<Callback>(shadow)(args...);
    } else {
        return reinterpret_cast<Callback>(shadow)(args...);
    }
}

// Preserve the exact function-pointer ABI and argument value categories while
// ensuring normal/C++-exception exits release the active generation lease.
template <typename Callback, typename... Args>
inline auto winand_invoke_guest_shadow_entry(void* shadow, Args&&... args)
        -> std::invoke_result_t<Callback, Args...> {
    struct LeaseEnd final {
        ~LeaseEnd() noexcept { winand_guest_jit_call_end(); }
    } lease_end;
    if constexpr (std::is_void_v<std::invoke_result_t<Callback, Args...>>) {
        reinterpret_cast<Callback>(shadow)(std::forward<Args>(args)...);
    } else {
        return reinterpret_cast<Callback>(shadow)(std::forward<Args>(args)...);
    }
}

// Forced guest-entry adapter for host-to-guest calls. Unlike the Bionic
// callback adapter below, this never treats an unrecognized address as a
// native callback: admission failure remains fail-closed. The SEH boundary
// restores only leases acquired by this call, while C++ exceptions continue
// through the normal language-level destructor path.
template <typename Callback, typename... Args>
    requires (std::is_void_v<std::invoke_result_t<Callback, Args...>> &&
              (std::is_trivially_destructible_v<std::remove_reference_t<Args>> && ...))
inline bool winand_invoke_guest_entry(Callback callback, Args&&... args) {
    if (!callback) return false;
    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return false;

    bool invoked = false;
    __try {
        winand_invoke_guest_shadow_entry<Callback, Args...>(
            shadow, std::forward<Args>(args)...);
        invoked = true;
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return invoked;
}

template <typename Callback, typename... Args>
    requires (!std::is_void_v<std::invoke_result_t<Callback, Args...>> &&
              !std::is_reference_v<std::invoke_result_t<Callback, Args...>> &&
              std::is_trivially_destructible_v<std::invoke_result_t<Callback, Args...>> &&
              (std::is_trivially_destructible_v<std::remove_reference_t<Args>> && ...))
inline bool winand_invoke_guest_entry(
        Callback callback, std::invoke_result_t<Callback, Args...>& result,
        Args&&... args) {
    if (!callback) return false;
    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return false;

    bool invoked = false;
    __try {
        result = winand_invoke_guest_shadow_entry<Callback, Args...>(
            shadow, std::forward<Args>(args)...);
        invoked = true;
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return invoked;
}

template <typename Callback, typename... Args>
    requires (std::is_void_v<std::invoke_result_t<Callback, Args...>> &&
              (std::is_trivially_destructible_v<Args> && ...))
inline bool winand_invoke_guest_callback(Callback callback, Args... args) {
    if (!callback) return false;
    const auto address = reinterpret_cast<uintptr_t>(callback);
    if (!winand_is_guest_code_range(address, 1) &&
        !winand_is_guest_host_function(address)) {
        callback(args...);
        return true;
    }

    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return false;

    bool invoked = false;
    __try {
        winand_invoke_guest_shadow_callback<Callback, Args...>(shadow, args...);
        invoked = true;
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return invoked;
}

template <typename Callback, typename... Args>
    requires (!std::is_void_v<std::invoke_result_t<Callback, Args...>> &&
              !std::is_reference_v<std::invoke_result_t<Callback, Args...>> &&
              std::is_trivially_destructible_v<std::invoke_result_t<Callback, Args...>> &&
              (std::is_trivially_destructible_v<Args> && ...))
inline bool winand_invoke_guest_callback(
        Callback callback, std::invoke_result_t<Callback, Args...>& result,
        Args... args) {
    if (!callback) return false;
    const auto address = reinterpret_cast<uintptr_t>(callback);
    if (!winand_is_guest_code_range(address, 1) &&
        !winand_is_guest_host_function(address)) {
        result = callback(args...);
        return true;
    }

    const size_t caller_depth = winand_guest_jit_call_depth();
    auto* const shadow = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(callback));
    if (!shadow) return false;

    bool invoked = false;
    __try {
        result = winand_invoke_guest_shadow_callback<Callback, Args...>(
            shadow, args...);
        invoked = true;
    } __except (winand_guest_callback_exception_filter(GetExceptionCode())) {
        winand_guest_jit_cleanup_to_depth(caller_depth);
    }
    return invoked;
}

template <typename Callback>
inline void* winand_invoke_guest_thread_start(
        Callback callback, void* argument) noexcept {
    void* result = nullptr;
    return winand_invoke_guest_callback(callback, result, argument)
        ? result : nullptr;
}

inline bool winand_invoke_guest_destructor(
        void (BIONIC_CALL *callback)(void*), void* argument) noexcept {
    return winand_invoke_guest_callback(callback, argument);
}

inline int winand_invoke_guest_phdr_callback(
        winand_phdr_callback callback, dl_phdr_info* info,
        size_t size, void* data) noexcept {
    int result = -1;
    return winand_invoke_guest_callback(callback, result, info, size, data)
        ? result : -1;
}
