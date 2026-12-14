#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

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

#ifdef __cplusplus
}
#endif
