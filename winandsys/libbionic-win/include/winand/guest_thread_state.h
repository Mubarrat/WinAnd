#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

// WinAnd Unified Guest Execution (WUGE) per-thread guest state.
//
// Windows owns the real thread state (TEB via GS, Windows TLS, the Windows
// syscall path). Android guest state -- the guest FS/GS bases, Bionic TCB/DTV
// pointers, and guest execution state -- lives in this struct, owned by
// WinAnd and anchored through one Windows TLS index (see tls.cpp). Guest code
// never writes the hardware FS/GS bases to represent Android.
//
// Ownership and lifetime contract:
// - tls.cpp owns one instance per host thread through C++ thread_local storage.
// - The Windows TLS slot is only a non-owning lookup anchor; it never owns or
//   destroys this object.
// - Clearing the anchor during guest-thread cleanup does not end the host
//   thread's C++ TLS lifetime. A later current() call on the same host thread
//   re-anchors the same state object.
//
// Field offsets matter: translated thunks load guest_fs_base / guest_gs_base
// through this struct, so the offsets are part of the thunk ABI and are
// pinned by static_assert below and by the test suite. Keep this a standard-
// layout, trivially-copyable data block: generated code depends on its exact
// memory representation and it must not acquire hidden C++ object state.
struct winand_guest_thread_state {
    // Guest segment bases (ordinary guest-owned values; never installed in
    // the hardware FS/GS registers to represent Android).
    std::uintptr_t guest_fs_base = 0;
    std::uintptr_t guest_gs_base = 0;

    // Bumped by guest-base setters and translated guest RDFSBASE/WRFSBASE/
    // RDGSBASE/WRGSBASE instructions. Any trace cache must re-read after a
    // generation mismatch.
    std::uint64_t guest_fs_generation = 0;
    std::uint64_t guest_gs_generation = 0;

    // Bionic TCB and the dynamic TLS vector, for guest TLS resolution and
    // diagnostics (including the native-bridge guest-state slot 10).
    void* bionic_tcb = nullptr;
    void* dtv = nullptr;

    // Logical guest R15. Physical R15 is never reserved for WinAnd; when a
    // trace caches the guest context in a register it preserves this value.
    std::uint64_t guest_r15 = 0;

    // Host Windows thread id that owns this state (diagnostics/lifecycle).
    std::uint32_t host_tid = 0;
    std::uint32_t reserved0 = 0;

    std::uint64_t reserved1 = 0;
    std::uint64_t reserved2 = 0;
};

static_assert(std::is_standard_layout_v<winand_guest_thread_state>);
static_assert(std::is_trivially_copyable_v<winand_guest_thread_state>);
static_assert(std::is_trivially_destructible_v<winand_guest_thread_state>);
static_assert(offsetof(winand_guest_thread_state, guest_fs_base) == 0);
static_assert(offsetof(winand_guest_thread_state, guest_gs_base) == 8);
static_assert(offsetof(winand_guest_thread_state, guest_fs_generation) == 16);
static_assert(offsetof(winand_guest_thread_state, guest_gs_generation) == 24);
static_assert(offsetof(winand_guest_thread_state, bionic_tcb) == 32);
static_assert(offsetof(winand_guest_thread_state, dtv) == 40);
static_assert(offsetof(winand_guest_thread_state, guest_r15) == 48);
static_assert(sizeof(winand_guest_thread_state) == 80);
static_assert(alignof(winand_guest_thread_state) == 8);
