#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/guest_code_identity.h"

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;

typedef struct winand_guest_pc_map_entry {
    size_t shadow_offset;
    size_t shadow_length;
    size_t guest_offset;
    size_t guest_length;
    uint8_t linear;
    // A shadow-only return/dispatch continuation maps to guest_offset, which
    // may equal the end of the source range. It consumes no source bytes.
    uint8_t continuation;
} winand_guest_pc_map_entry;

struct dl_phdr_info {
    uint64_t dlpi_addr;
    const char* dlpi_name;
    const Elf64_Phdr* dlpi_phdr;
    uint16_t dlpi_phnum;
    unsigned long long dlpi_adds;
    unsigned long long dlpi_subs;
    size_t dlpi_tls_modid;
    void* dlpi_tls_data;
};

#ifdef __cplusplus
extern "C" {
#endif

typedef int (BIONIC_CALL *winand_phdr_callback)(struct dl_phdr_info*, size_t, void*);
BIONIC_API int dl_iterate_phdr(winand_phdr_callback callback, void* data);
BIONIC_API int winand_register_guest_jit_code_range(const void* begin, size_t size);
BIONIC_API void winand_unregister_guest_jit_code_range(const void* begin, size_t size);
BIONIC_API bool winand_is_guest_code_range(uintptr_t pc, size_t length);
// Writes "<path>+0x<offset>" (or "jit-cache+0x<offset>") for a guest address.
// Returns the number of bytes written (excluding NUL), or -1 if unknown.
BIONIC_API int winand_describe_guest_address(uintptr_t pc, char* buffer, size_t size);
// WUGE executable-memory generations: the current generation of the
// executable mapping containing an address (0 when none), and the single
// generation covering a whole range (0 when the range spans mappings or is
// not executable). Bumped on mmap publish, mprotect exec transitions,
// munmap/mremap, and MADV_DONTNEED zero-fill of executable pages.
BIONIC_API uint64_t winand_guest_exec_generation(const void* address);
BIONIC_API uint64_t winand_guest_exec_range_generation(const void* address, size_t length);
// WUGE shadow-PC reconstruction. Thunks map to their single guest instruction;
// immutable translated ranges map linearly to their guest source range.
// winand_guest_pc_for_shadow resolves either kind of translated PC.
BIONIC_API int winand_register_guest_thunk_range(const void* begin, size_t size,
                                                 uintptr_t guest_pc);
// Dynamic thunk mappings remain invisible until their owning shadow range is
// registered, and are removed with that shadow's lifetime.
BIONIC_API int winand_register_guest_shadow_thunk_range(const void* begin,
    size_t size, uintptr_t guest_pc, const void* owner_shadow_begin);
BIONIC_API void winand_unregister_guest_thunk_range(const void* begin, size_t size);
// True only when pc is inside a published owner-bound thunk belonging to the
// supplied immutable shadow. Used to admit intra-generation transfers into
// helper thunks without treating them as independent guest code generations.
BIONIC_API bool winand_is_guest_shadow_thunk_for_owner(uintptr_t pc,
    const void* owner_shadow_begin);
// True for both pending and published owner-bound thunks. Translation uses
// this to retain helper slots across the publication window and to reclaim
// slots only after the owning shadow has been unregistered.
BIONIC_API bool winand_guest_shadow_thunk_registered_for_owner(uintptr_t pc,
    const void* owner_shadow_begin);
// Register an immutable translated-code range while its owning shadow is
// alive. Registration is pending until activate succeeds, so metadata appears
// atomically with the published generation. Guest PCs are reconstructed
// linearly and source identity/generation are retained for runtime consumers.
BIONIC_API int winand_register_guest_shadow_range(const void* translated_begin,
    size_t size, uintptr_t guest_begin, uint64_t source_object_id,
    uint64_t source_backing_offset, uint64_t source_generation);
BIONIC_API int winand_register_guest_shadow_range_mapped(
    const void* translated_begin, size_t translated_size,
    uintptr_t guest_begin, size_t guest_size,
    uint64_t source_object_id, uint64_t source_backing_offset,
    uint64_t source_generation, const winand_guest_pc_map_entry* pc_map,
    size_t pc_map_count);
BIONIC_API bool winand_activate_guest_shadow_range(const void* translated_begin,
                                                    size_t size);
BIONIC_API void winand_unregister_guest_shadow_range(const void* translated_begin,
                                                       size_t size);
BIONIC_API int winand_guest_jit_publish_image_code(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count);
BIONIC_API int winand_guest_jit_publish_image_code_with_dispatcher(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count, winand_guest_control_flow_dispatcher dispatcher);
// Static-image publication variant that atomically registers translated Linux
// SYSCALL gateway sites alongside control-flow traps. Offsets refer to the
// immutable guest source and must map to UD2 instructions in the shadow.
// Checks for an admitted shadow of this exact source range and dispatcher.
// Execution still requires acquisition of a generation lease.
BIONIC_API bool winand_guest_jit_has_image_shadow(const void* guest_entry,
    size_t source_size, winand_guest_control_flow_dispatcher dispatcher);
BIONIC_API int winand_guest_jit_publish_image_code_with_dispatcher_and_syscalls(
    const void* guest_entry, size_t source_size, void* shadow_address,
    size_t shadow_allocation_size, size_t translated_size,
    const winand_guest_pc_map_entry* pc_map, size_t pc_map_count,
    const size_t* instruction_entries, size_t instruction_entry_count,
    const size_t* syscall_offsets, size_t syscall_site_count,
    const winand_guest_control_flow_site* control_flow_sites,
    size_t control_flow_site_count, winand_guest_control_flow_dispatcher dispatcher);
BIONIC_API bool winand_guest_shadow_location_for_pc(uintptr_t translated_pc,
    uintptr_t* guest_pc, uint64_t* source_object_id,
    uint64_t* source_backing_offset, uint64_t* source_generation,
    uintptr_t* translated_offset);
BIONIC_API bool winand_guest_jit_active_shadow_location(uintptr_t translated_pc,
    uintptr_t* guest_pc, uint64_t* source_object_id,
    uint64_t* source_backing_offset, uint64_t* source_generation,
    uintptr_t* translated_offset);
typedef int (BIONIC_CALL *winand_guest_image_callback_dispatcher)(
    const void* guest_entry, size_t code_size, void* argument);
typedef int (BIONIC_CALL *winand_guest_image_code_preparer)(
    const void* guest_entry, size_t code_size);
struct winand_guest_image_function {
    const void* guest_entry;
    size_t code_size;
    winand_guest_image_code_preparer preparer;
    winand_guest_image_callback_dispatcher dispatcher;
};
BIONIC_API int winand_register_guest_image_function(
    const void* image_base, const void* guest_entry, size_t code_size,
    winand_guest_image_code_preparer preparer,
    winand_guest_image_callback_dispatcher dispatcher);
BIONIC_API int winand_register_guest_image_functions(
    const void* image_base, const struct winand_guest_image_function* functions,
    size_t count);
BIONIC_API int winand_prepare_guest_image_code(const void* guest_entry);
BIONIC_API int winand_dispatch_guest_image_callback(
    const void* image_owner, const void* guest_entry, void* argument);
// Native import entrypoints are callable from guest SysV code but do not
// belong to a guest ELF image. Register their exact resolved addresses against
// the importing image so WUGE can distinguish them from guest targets.
BIONIC_API int winand_register_guest_host_function(
    const void* importing_image_base, const void* host_function);
BIONIC_API bool winand_is_guest_host_function(uintptr_t address);
BIONIC_API bool winand_guest_pc_for_shadow(uintptr_t pc, uintptr_t* guest_pc,
                                           uintptr_t* thunk_offset);

#ifdef __cplusplus
}
#endif
