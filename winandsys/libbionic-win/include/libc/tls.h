#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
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
