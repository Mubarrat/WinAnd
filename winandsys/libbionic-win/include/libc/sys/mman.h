#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/guest_code_identity.h"
#include "libc/linux/memfd.h"

#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_FAILED ((void*)-1)
#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED 2
#define MREMAP_DONTUNMAP 4
#define MS_ASYNC 1
#define MS_INVALIDATE 2
#define MS_SYNC 4
#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4
#define MADV_DONTFORK 10
#define MADV_DOFORK 11
#define POSIX_MADV_NORMAL MADV_NORMAL
#define POSIX_MADV_RANDOM MADV_RANDOM
#define POSIX_MADV_SEQUENTIAL MADV_SEQUENTIAL
#define POSIX_MADV_WILLNEED MADV_WILLNEED
#define POSIX_MADV_DONTNEED MADV_DONTNEED

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int memfd_create(const char* name, unsigned flags);

BIONIC_API void* mmap(void* address, size_t length, int protection, int flags, int fd, int64_t offset);
BIONIC_API void* mmap64(void* address, size_t length, int protection, int flags, int fd, int64_t offset);
BIONIC_API int munmap(void* address, size_t length);
BIONIC_API void* mremap(void* address, size_t old_size, size_t new_size, int flags, ...);
BIONIC_API int mprotect(void* address, size_t length, int protection);
BIONIC_API int msync(void* address, size_t length, int flags);
BIONIC_API int mlock(const void* address, size_t length);
BIONIC_API int munlock(const void* address, size_t length);
BIONIC_API int mincore(void* address, size_t length, unsigned char* residency);
BIONIC_API int madvise(void* address, size_t length, int advice);
BIONIC_API int posix_madvise(void* address, size_t length, int advice);

// WUGE executable-memory generations (WinAnd-internal, also declared in
// libc/link.h): current generation of the executable-capable mapping
// containing an address, or of the whole range when a single mapping covers
// it; 0 when no such mapping covers it. Anonymous mappings are
// executable-capable (mprotect may grant PROT_EXEC later). Bumped on mmap
// publish, mprotect exec transitions, munmap/mremap, and MADV_DONTNEED
// zero-fill of executable pages. Plain writes through a writable alias do
// not bump yet (write-barrier tracking is a later phase).
BIONIC_API uint64_t winand_guest_exec_generation(const void* address);
BIONIC_API uint64_t winand_guest_exec_range_generation(const void* address, size_t length);

// WUGE JIT code publication and invalidation.
// These allow dynamic-code translators (e.g. ART JIT) to publish generated
// executable memory and invalidate cached translations when code changes.
// Backing identities and offsets come from WinAnd's guest memory registry;
// aliases of shared file mappings are associated automatically. The query
// API returns a stable process-local backing identity for executable ranges.
BIONIC_API uint64_t winand_guest_jit_publish(void* code, size_t length);
// Publishes a complete code allocation while translating only its executable
// instruction prefix. `instruction_length` must be nonzero and no larger than
// `allocation_length`; the remaining bytes stay immutable data in the same
// published generation and are included in alias invalidation.
BIONIC_API uint64_t winand_guest_jit_publish_code(
    void* code, size_t allocation_length, size_t instruction_length);
// Runtime-adapter publication for a newly committed method. The producer
// must serialize code-cache reuse, call this before exposing the method
// entrypoint, and ensure code cannot enter while translation runs. The
// producer retains responsibility for later code-cache invalidation; unlike
// the general publication API this leaves writable aliases open for the
// runtime's allocator.
BIONIC_API uint64_t winand_guest_jit_publish_producer_code(
    void* code, size_t allocation_length, size_t instruction_length);
// Called only by the active translator callback. Records a syscall instruction
// offset so the memory authority can register it with the shared guest syscall
// gateway when this code generation is published.
BIONIC_API int winand_guest_jit_record_syscall_site(size_t instruction_offset);
// Installs the process's JIT translation callback. Publication fails closed
// until one is registered. The callback runs under the mapping registry lock,
// must not call mapping APIs, and must validate fully before writing its
// result through writable_alias. Passing nullptr removes the callback.
BIONIC_API void winand_guest_jit_set_translator(
    int (*translator)(void* executable_code, void* writable_alias, size_t length));
BIONIC_API uint64_t winand_guest_jit_invalidate(void* code, size_t length);
BIONIC_API uint64_t winand_guest_jit_generation(const void* code, size_t length);
BIONIC_API uint64_t winand_guest_jit_track_alias(void* alias, size_t length,
    const void* source, size_t source_offset);

#ifdef __cplusplus
}
#endif
