#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "winand/guest_thread_state.h"
#include <stdbool.h>

struct bionic_tls_index {
    uint64_t module;
    uint64_t offset;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API uint64_t winand_tls_register(const void* initialization, size_t initialized_size,
                                      size_t total_size, size_t alignment);
BIONIC_API void winand_tls_unregister(uint64_t module);
BIONIC_API void winand_cleanup_guest_thread(void);
BIONIC_API void* winand_tls_peek(uint64_t module);
BIONIC_API void* __tls_get_addr(const struct bionic_tls_index* index);
BIONIC_API bool winand_guest_fs_hardware_available(void);
BIONIC_API unsigned long long winand_guest_fs_recovery_count(void);
BIONIC_API void winand_reinstall_guest_fs(void);
BIONIC_API int winand_enter_guest_fs(uintptr_t* previous);
BIONIC_API void winand_leave_guest_fs(uintptr_t previous);
BIONIC_API void winand_restore_native_fs_for_exit(void);
BIONIC_API uintptr_t winand_guest_gs_base(void);
BIONIC_API void android_reset_stack_guards(void);
BIONIC_API uint64_t winand_guest_fs_static_tls_layout(void);
BIONIC_API uint64_t winand_guest_gs_static_tls_layout(void);
BIONIC_API bool winand_guest_gs_translation_active(void);
BIONIC_API void winand_enter_guest_gs_translation(void);
BIONIC_API void winand_leave_guest_gs_translation(void);

// WUGE: per-thread GuestThreadState anchored through one Windows TLS index.
// winand_guest_thread_state_current() lazily creates the state for the calling
// host thread; the _peek variant returns nullptr without creating it (safe
// from fault handlers and thread-exit paths). The generations and the
// anchor fast-path flag are exposed for translated-thunk validation and
// diagnostics.
BIONIC_API struct winand_guest_thread_state* winand_guest_thread_state_peek(void);
BIONIC_API struct winand_guest_thread_state* winand_guest_thread_state_current(void);
BIONIC_API uint64_t winand_guest_thread_state_fs_generation(void);
BIONIC_API uint64_t winand_guest_thread_state_gs_generation(void);
BIONIC_API bool winand_guest_thread_anchor_fast_path(void);
BIONIC_API unsigned long winand_guest_thread_anchor_index(void);
BIONIC_API void winand_set_guest_fs_base(uintptr_t base);
BIONIC_API void winand_set_guest_gs_base(uintptr_t base);
// Returns the validated GS-relative TEB offset of the Windows TLS slot that
// mirrors a fixed Bionic FS slot. guest_offset must be an aligned slot offset
// from 0 through 88; zero means the inline TEB path is unavailable.
BIONIC_API uint32_t winand_guest_fs_slot_teb_displacement(uint32_t guest_offset);

#ifdef __cplusplus
}

namespace winand {

// Enable translated guest GS operands without changing this thread's guest GS base.
class GuestGsTranslationScope {
public:
    explicit GuestGsTranslationScope(bool active = true) : active_(active) {
        if (active_) winand_enter_guest_gs_translation();
    }
    ~GuestGsTranslationScope() { if (active_) winand_leave_guest_gs_translation(); }
    GuestGsTranslationScope(const GuestGsTranslationScope&) = delete;
    GuestGsTranslationScope& operator=(const GuestGsTranslationScope&) = delete;

private:
    bool active_;
};

class GuestFsScope {
public:
    GuestFsScope() : active_(winand_enter_guest_fs(&previous_) == 0) {}
    ~GuestFsScope() { if (active_) winand_leave_guest_fs(previous_); }
    GuestFsScope(const GuestFsScope&) = delete;
    GuestFsScope& operator=(const GuestFsScope&) = delete;
    bool active() const { return active_; }

private:
    uintptr_t previous_ = 0;
    bool active_;
};

} // namespace winand
#endif
