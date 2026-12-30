#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
#include <memory>
#endif

typedef struct winand_guest_code_identity {
    uint64_t object_id;
    uint64_t backing_offset;
    uint64_t object_generation;
} winand_guest_code_identity;

// Opaque execution lease. Initialize to zero, acquire before entering a
// published code range, and release after leaving it. Do not copy an acquired
// lease or release it more than once.
typedef struct winand_guest_code_lease {
    void* opaque;
} winand_guest_code_lease;

typedef struct winand_guest_control_flow_site {
    size_t instruction_offset;
    size_t shadow_offset;
    size_t instruction_length;
    uint8_t kind;
} winand_guest_control_flow_site;

typedef int (*winand_guest_control_flow_dispatcher)(uintptr_t guest_pc,
    const uint8_t* original_instruction, size_t instruction_length,
    uint8_t control_flow_kind, void* host_context);

typedef struct winand_guest_unwind_program {
    uint64_t function_begin;
    uint64_t function_end;
    uint64_t code_alignment;
    int64_t data_alignment;
    uint64_t return_register;
    const void* cie_instructions;
    size_t cie_instruction_size;
    const void* fde_instructions;
    size_t fde_instruction_size;
    uint8_t has_personality_augmentation;
    uint8_t has_lsda_encoding;
    uint8_t has_fde_augmentation;
    uint8_t has_signal_frame;
    uint8_t has_legacy_eh_augmentation;
} winand_guest_unwind_program;

typedef struct winand_guest_unwind_program_info {
    uintptr_t function_begin;
    uintptr_t function_end;
    uint64_t code_alignment;
    int64_t data_alignment;
    uint64_t return_register;
    size_t cie_instruction_size;
    size_t fde_instruction_size;
    uint8_t has_personality_augmentation;
    uint8_t has_lsda_encoding;
    uint8_t has_fde_augmentation;
    uint8_t has_signal_frame;
    uint8_t has_legacy_eh_augmentation;
} winand_guest_unwind_program_info;

#ifdef __cplusplus
extern "C" {
#endif


// Register validated source FDE programs for an already registered image.
// Instruction bytes are copied; the caller may release its input immediately.
BIONIC_API int winand_register_image_unwind_programs(const void* image_base,
    const winand_guest_unwind_program* programs, size_t count);
// Two-call copy API: pass null instruction buffers to obtain required sizes,
// then call again with buffers of those sizes. Returns 1 when an exact FDE is
// available, 0 when no FDE covers the entry, and -1 on invalid arguments.
BIONIC_API int winand_guest_jit_copy_static_unwind_program(const void* guest_entry,
    winand_guest_unwind_program_info* info, void* cie_buffer, size_t cie_capacity,
    void* fde_buffer, size_t fde_capacity);
// Stage a synthetic .eh_frame record for the next publication of guest_entry.
// The publisher validates and installs it in the same transaction as the shadow.
// fde_offset identifies the FDE record (not the CIE) within frame_data.
BIONIC_API int winand_guest_jit_stage_unwind_info(const void* guest_entry,
    const void* frame_data, size_t frame_size, size_t fde_offset);
BIONIC_API void winand_guest_jit_cancel_staged_unwind_info(const void* guest_entry);
// Resolve a translated PC to its generation-owned FDE. The returned pointer
// remains valid while the caller holds the corresponding guest execution lease.
BIONIC_API int winand_guest_jit_find_unwind_info(const void* shadow_pc,
    void** fde, void** function_base);

// Returns the backing identity and code-range generation for a published,
// executable range contained in one WinAnd-managed mapping. The complete
// range must belong to one published generation. Returns -1 and
// sets errno when the range is invalid, unpublished, or crosses a mapping
// boundary. The output is zeroed on failure.
BIONIC_API int winand_guest_jit_query(const void* code, size_t length,
                                      winand_guest_code_identity* identity);

// Hold an execution lease only if `expected_identity` still describes the
// complete published range at `code`. Obtain it with winand_guest_jit_query
// when building the dispatch entry. A mismatch (including republishing the
// same address with a new generation) fails with -1 and sets errno. Invalidation
// waits for acquired leases to drain and prevents new leases while it changes
// publication state. The leased range must lie within the translated
// instruction prefix; an associated literal-data tail can be queried for its
// identity but cannot be entered through a lease. Every dispatcher that may
// enter generated code must hold the lease for the entire execution interval;
// direct calls that bypass this API are not protected.
// Entered leases are thread-affine and must be released on their acquiring
// thread after nested WUGE entries return in LIFO order. A wrong-thread or
// out-of-order release of an entered lease leaves it active; a dormant lease
// may be released by a different thread (for example, when its owner deletes
// a pthread key).
BIONIC_API int winand_guest_jit_acquire(const void* code, size_t length,
    const winand_guest_code_identity* expected_identity,
    winand_guest_code_lease* lease);
// Resolve an arbitrary guest code address to the current published code
// generation and acquire its execution lease atomically. This operation fails
// for unpublished addresses, non-instruction boundaries, and literal-data
// tails. It resolves to the current generation
// at the address; callers retaining a prior identity must compare it with the
// returned identity before dispatch. Use winand_guest_jit_lease_entry to
// enter the shadow; acquisition alone does not install active execution state.
BIONIC_API int winand_guest_jit_acquire_guest_entry(const void* guest_entry,
    winand_guest_code_identity* identity, winand_guest_code_lease* lease);
// Resolve a guest entrypoint within the leased range to its immutable host
// executable shadow. The returned pointer is valid only until lease release.
BIONIC_API void* winand_guest_jit_lease_entry(
    const winand_guest_code_lease* lease, const void* guest_entry);
BIONIC_API void winand_guest_jit_release(winand_guest_code_lease* lease);

// Acquire and enter a guest target for a translated call. A successful call
// returns its immutable shadow entry and retains the generation lease until
// winand_guest_jit_call_end(). Calls may nest, but must end in LIFO order on
// the acquiring thread. Failure returns nullptr without entering guest code.
BIONIC_API void* winand_guest_jit_call_begin(const void* guest_entry);
BIONIC_API void winand_guest_jit_call_end(void);
// Return the current thread's nested dispatcher depth. Exception boundaries
// capture this before entering guest code and use cleanup_to_depth so a fault
// releases only frames created inside that boundary, not its caller's lease.
BIONIC_API size_t winand_guest_jit_call_depth(void);
BIONIC_API void winand_guest_jit_cleanup_to_depth(size_t depth);
// Guest CALL/RET dispatch protocol. The guest return PC is recorded separately
// from the host shadow address so guest stack contents remain guest-visible.
// guest_return resolves it in the still-leased caller generation, then drops
// the callee lease and returns the caller's shadow PC. Both operations are
// thread-affine and must follow guest control-flow nesting.
BIONIC_API void* winand_guest_jit_guest_call_begin(const void* guest_entry,
    const void* guest_return_pc);
BIONIC_API void* winand_guest_jit_guest_return(const void* guest_return_pc);
// A guest PLT stub may tail-jump to a resolved native import. When the call
// originated in the same active shadow, validate and preserve its hardware
// return continuation. A root guest entry may tail-jump to a native import;
// preserve its executable host-adapter return PC and let the adapter release
// the root lease. For a cross-shadow guest call, replace the guest return
// address with the caller's shadow continuation and retire the PLT stub's
// lease before native return.
BIONIC_API void* winand_guest_jit_guest_host_tail_transfer(
    void* guest_stack_return_slot);
// Transfers the active guest call frame to a tail-jump target in another
// published generation. The current guest return PC and call nesting remain
// unchanged; the old execution lease is released only after the target lease
// has entered successfully.
BIONIC_API void* winand_guest_jit_guest_tail_transfer(const void* guest_entry);
// Completes an outer guest entry whose RET returns to its host adapter. The
// lease remains owned by the adapter's call scope and is released there.
BIONIC_API int winand_guest_jit_guest_root_return(const void* host_return_pc);
// Release any call scopes left on this Bionic thread after its guest
// destructors have run. This is thread-exit cleanup, not exception unwinding.
BIONIC_API void winand_guest_jit_cleanup_thread(void);

// Invalidation (declared in libc/sys/mman.h) withdraws only overlapping
// published ranges. It reopens a sealed alias page only when no retained
// published bytes share that backing page. Pages containing retained code
// remain read-only until their last published range is invalidated.

#ifdef __cplusplus
}

namespace bionic {
// Copy descriptors and retain the mapping owner with the registered image.
BIONIC_API int register_mapped_image_unwind_programs(const void* image_base,
    const winand_guest_unwind_program* programs, size_t count,
    const std::shared_ptr<const void>& mapping_owner);

// Attach a dynamically resolved native function to the active static ELF
// caller. Native callers and non-function symbols need no registration.
int register_guest_dynamic_import(const void* address) noexcept;
}
#endif
