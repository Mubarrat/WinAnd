#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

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

#ifdef __cplusplus
extern "C" {
#endif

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
// A guest PLT stub may tail-jump to a resolved native import. Replace the
// guest return address on its stack with the caller's shadow continuation,
// then retire the PLT stub's lease before native code returns into the caller.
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
#endif
