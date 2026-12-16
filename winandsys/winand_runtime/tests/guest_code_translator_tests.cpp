#include "winand/guest_code_translator.h"
#include "winand/invoke_published_guest_code.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <array>
#include <cstdint>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <stdexcept>
#include <cstdio>
#include <source_location>
#include <thread>
#include <vector>
#include <chrono>
#include <cstring>

namespace {

void require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
        std::abort();
    }
}

template <typename F>
void require_rejected(F&& operation) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    std::abort();
}

bool guest_code_raises_unhandled_ud2(void* code) {
    using GuestFunction = int (*)();
    __try {
        (void)reinterpret_cast<GuestFunction>(code)();
    } __except(GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION
                   ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
    return false;
}

size_t observed_publication_instruction_length = 0;
unsigned publication_translator_calls = 0;

int record_publication_instruction_length(void*, void*, size_t length) {
    observed_publication_instruction_length = length;
    ++publication_translator_calls;
    return 0;
}

void publication_cache_tracks_translated_instruction_prefix() {
    constexpr size_t page_size = 4096;
    const int fd = memfd_create("wuge-prefix-coverage", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::fill(writable, writable + page_size, 0x90);
    publication_translator_calls = 0;
    observed_publication_instruction_length = 0;
    winand_guest_jit_set_translator(record_publication_instruction_length);

    const auto short_generation = winand_guest_jit_publish_code(executable, 16, 1);
    require(short_generation != 0 && publication_translator_calls == 1 &&
            observed_publication_instruction_length == 1);
    require(winand_guest_jit_publish_code(executable, 16, 1) == short_generation &&
            publication_translator_calls == 1);

    const auto long_generation = winand_guest_jit_publish_code(executable, 16, 2);
    require(long_generation != 0 && long_generation != short_generation &&
            publication_translator_calls == 2 && observed_publication_instruction_length == 1);
    require(winand_guest_jit_publish_code(executable, 16, 2) == long_generation &&
            publication_translator_calls == 2);

    require(winand_guest_jit_invalidate(executable, 16) != 0);
    const auto republished_generation = winand_guest_jit_publish_code(executable, 16, 2);
    require(republished_generation != 0 && republished_generation != long_generation &&
            publication_translator_calls == 3 && observed_publication_instruction_length == 2);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(writable, page_size) == 0);
    require(munmap(executable, page_size) == 0);
    require(close(fd) == 0);
}

uint32_t test_teb_tls_displacement(uint32_t guest_offset) {
    return guest_offset <= 88 && guest_offset % 8 == 0 ? 0x1500 + guest_offset : 0;
}

uint32_t resolve_live_bionic_slot(uint32_t guest_offset) {
    return winand_guest_fs_slot_teb_displacement(guest_offset);
}

void translates_exact_art_thread_load_without_shifting_code() {
    constexpr std::array<uint8_t, 10> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.translated_thread_accesses == 1);
    require(translated.bytes.size() == code.size());
    require(translated.bytes[0] == 0x65);
    require(translated.bytes[1] == code[1]);
    require(translated.bytes[2] == code[2]);
    require(translated.bytes[3] == code[3]);
    require(translated.bytes[4] == code[4]);
    require(translated.bytes[5] == 0x58 && translated.bytes[6] == 0x15 &&
            translated.bytes[7] == 0 && translated.bytes[8] == 0);
    require(translated.bytes[9] == 0xc3);

    constexpr std::array<uint8_t, 10> extended_register_code{
        0x64, 0x4c, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto extended = winand::guest::TranslatePublishedGuestCode(
        extended_register_code, test_teb_tls_displacement);
    require(extended.translated_thread_accesses == 1 && extended.bytes[0] == 0x65 &&
            extended.bytes[1] == 0x4c);

    constexpr std::array<uint8_t, 19> two_tls_slots{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x64, 0x4c, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_slots = winand::guest::TranslatePublishedGuestCode(
        two_tls_slots, test_teb_tls_displacement);
    require(translated_slots.translated_thread_accesses == 2);
    require(translated_slots.bytes.size() == two_tls_slots.size());
    require(translated_slots.bytes[0] == 0x65 && translated_slots.bytes[5] == 0x00 &&
            translated_slots.bytes[6] == 0x15);
    require(translated_slots.bytes[9] == 0x65 && translated_slots.bytes[14] == 0x58 &&
            translated_slots.bytes[15] == 0x15 && translated_slots.bytes[18] == 0xc3);
}

void translates_other_read_only_absolute_tls_operations_without_resizing() {
    // movzx eax, byte ptr fs:[0x59] reads byte one of the mirrored slot at 0x58.
    constexpr std::array<uint8_t, 10> byte_load{
        0x64, 0x0f, 0xb6, 0x04, 0x25, 0x59, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_load = winand::guest::TranslatePublishedGuestCode(
        byte_load, test_teb_tls_displacement);
    require(translated_load.translated_thread_accesses == 1);
    require(translated_load.bytes.size() == byte_load.size());
    require(translated_load.bytes[0] == 0x65 && translated_load.bytes[5] == 0x59 &&
            translated_load.bytes[6] == 0x15 && translated_load.bytes[7] == 0x00 &&
            translated_load.bytes[8] == 0x00);

    // cmp rax, qword ptr fs:[0x58] reads the same slot and only writes flags.
    constexpr std::array<uint8_t, 9> compare{
        0x64, 0x48, 0x3b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    const auto translated_compare = winand::guest::TranslatePublishedGuestCode(
        compare, test_teb_tls_displacement);
    require(translated_compare.translated_thread_accesses == 1 &&
            translated_compare.bytes.size() == compare.size() &&
            translated_compare.bytes[0] == 0x65 && translated_compare.bytes[5] == 0x58 &&
            translated_compare.bytes[6] == 0x15);
}

void rejects_unsupported_guest_operations_before_publishing_bytes() {
    constexpr std::array<uint8_t, 9> unaligned_fs_slot{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x51, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            unaligned_fs_slot, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 9> gs_access{
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            gs_access, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 9> fs_store{
        0x64, 0x48, 0x89, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(fs_store, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 4> indexed_fs_load{0x64, 0x48, 0x8b, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            indexed_fs_load, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 10> cross_slot_fs_load{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x5c, 0x00, 0x00, 0x00, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            cross_slot_fs_load, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 5> write_fs_base{0xf3, 0x48, 0x0f, 0xae, 0xd0};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            write_fs_base, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 3> swapgs{0x0f, 0x01, 0xf8};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            swapgs, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 1> truncated{0x64};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            truncated, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 1> simple{0xc3};
    const auto unchanged = winand::guest::TranslatePublishedGuestCode(simple, nullptr);
    require(unchanged.bytes.size() == simple.size() && unchanged.bytes[0] == simple[0] &&
            unchanged.translated_thread_accesses == 0);

    constexpr std::array<uint8_t, 9> valid_fs_load{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(valid_fs_load, nullptr);
    });
}

void rejects_guest_gs_without_partially_translating_the_code_range() {
    // The first instruction is a supported FS slot load. The second is a GS
    // load whose semantics require a guest GS base, not the host TEB. The
    // current in-place publisher cannot grow code or update ART PC metadata,
    // so the complete range must fail atomically instead of partially
    // rewriting the FS instruction.
    std::array<uint8_t, 19> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0xc3};
    const auto original = code;
    require(winand::guest::TranslatePublishedGuestCodeInPlace(
        code.data(), code.data(), code.size()) != 0);
    require(code == original);

    constexpr std::array<uint8_t, 9> gs_store{
        0x65, 0x48, 0x89, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            gs_store, test_teb_tls_displacement);
    });
}

void dynamic_syscalls_are_rewritten_and_reported_to_the_publication_layer() {
    constexpr std::array<uint8_t, 8> code{
        0xb8, 39, 0x00, 0x00, 0x00, 0x0f, 0x05, 0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.bytes.size() == code.size());
    require(translated.bytes[5] == 0x0f && translated.bytes[6] == 0x0b);
    require(translated.syscall_sites.size() == 1 && translated.syscall_sites[0] == 5);

    constexpr std::array<uint8_t, 4> prefixed_syscall{0x66, 0x0f, 0x05, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            prefixed_syscall, test_teb_tls_displacement);
    });
}

void translated_instruction_reads_current_windows_thread_slot() {
    const auto displacement = winand_guest_fs_slot_teb_displacement(88);
    if (!displacement) {
        wchar_t disabled[2]{};
        const bool explicitly_disabled =
            GetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", disabled, 2) == 1 &&
            disabled[0] == L'1';
        require(explicitly_disabled);
        return;
    }

    constexpr uintptr_t expected = 0x123456789abcdef0ULL;
    const auto previous_gs = winand_guest_gs_base();
    winand_set_guest_gs_base(expected);
    constexpr std::array<uint8_t, 10> source{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    auto translated = winand::guest::TranslatePublishedGuestCode(
        source, resolve_live_bionic_slot);
    auto* executable = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, translated.bytes.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    require(executable != nullptr);
    std::copy(translated.bytes.begin(), translated.bytes.end(), executable);
    DWORD old_protection = 0;
    require(VirtualProtect(executable, translated.bytes.size(), PAGE_EXECUTE_READ, &old_protection));
    require(FlushInstructionCache(GetCurrentProcess(), executable, translated.bytes.size()));
    using ReadTebSlot = uintptr_t (*)();
    const auto read = reinterpret_cast<ReadTebSlot>(executable);
    require(read() == expected);

    constexpr std::array<uint8_t, 10> byte_load{
        0x64, 0x0f, 0xb6, 0x04, 0x25, 0x59, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_byte_load = winand::guest::TranslatePublishedGuestCode(
        byte_load, resolve_live_bionic_slot);
    require(translated_byte_load.translated_thread_accesses == 1);
    auto* byte_load_code = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, translated_byte_load.bytes.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    require(byte_load_code != nullptr);
    std::copy(translated_byte_load.bytes.begin(), translated_byte_load.bytes.end(), byte_load_code);
    require(VirtualProtect(byte_load_code, translated_byte_load.bytes.size(),
                           PAGE_EXECUTE_READ, &old_protection));
    require(FlushInstructionCache(GetCurrentProcess(), byte_load_code,
                                  translated_byte_load.bytes.size()));
    using ReadByte = uint32_t (*)();
    require(reinterpret_cast<ReadByte>(byte_load_code)() == 0xde);
    require(VirtualFree(byte_load_code, 0, MEM_RELEASE));

    // A length-preserving FS-to-TEB rewrite must not disturb the compared
    // register or the flags produced by the original CMP.
    std::array<uint8_t, 26> compare_and_return_equal{
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
        0x64, 0x48, 0x3b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3};
    std::memcpy(compare_and_return_equal.data() + 2, &expected, sizeof(expected));
    const auto compare_translated = winand::guest::TranslatePublishedGuestCode(
        compare_and_return_equal, resolve_live_bionic_slot);
    auto* compare_code = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, compare_translated.bytes.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    require(compare_code != nullptr);
    std::copy(compare_translated.bytes.begin(), compare_translated.bytes.end(), compare_code);
    require(VirtualProtect(compare_code, compare_translated.bytes.size(),
                           PAGE_EXECUTE_READ, &old_protection));
    require(FlushInstructionCache(GetCurrentProcess(), compare_code,
                                  compare_translated.bytes.size()));
    using CompareGuestSlot = uint32_t (*)();
    require(reinterpret_cast<CompareGuestSlot>(compare_code)() == 1);
    require(VirtualFree(compare_code, 0, MEM_RELEASE));
    winand_set_guest_gs_base(previous_gs);
    require(VirtualFree(executable, 0, MEM_RELEASE));
}

void publication_translates_shared_alias_before_exposure() {
    const auto displacement = winand_guest_fs_slot_teb_displacement(88);
    if (!displacement) {
        wchar_t disabled[2]{};
        const bool explicitly_disabled =
            GetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", disabled, 2) == 1 &&
            disabled[0] == L'1';
        require(explicitly_disabled);
        return;
    }

    constexpr size_t mapping_size = 4096;
    constexpr uintptr_t expected = 0x1122334455667788ULL;
    const auto previous_gs = winand_guest_gs_base();
    winand_set_guest_gs_base(expected);
    const int fd = memfd_create("wuge-dynamic-translate", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, mapping_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* executable_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED &&
            executable_alias != MAP_FAILED);
    constexpr std::array<uint8_t, 10> source{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    std::copy(source.begin(), source.end(), writable);

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    const auto generation = winand_guest_jit_publish(executable, source.size());
    winand_guest_jit_set_translator(nullptr);
    require(generation != 0 && executable[0] == 0x65);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    require(identity.object_id != 0 && identity.object_generation == generation);
    using ReadTebSlot = uintptr_t (*)();
    require(reinterpret_cast<ReadTebSlot>(executable)() == expected);

    require(winand_guest_jit_invalidate(executable, source.size()) != 0);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);

    constexpr std::array<uint8_t, 19> unsupported_after_supported{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    std::copy(unsupported_after_supported.begin(), unsupported_after_supported.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable, unsupported_after_supported.size()) == 0);
    winand_guest_jit_set_translator(nullptr);
    require(executable[0] == 0x64 && executable[9] == 0x65);
    require(winand_guest_jit_query(executable, unsupported_after_supported.size(), &identity) == -1);

    // A partial invalidation is rejected while any other range in the shared
    // object remains published. After whole-object retirement, adjacent ranges
    // can be republished with distinct generations.
    writable[1] = 0xc3;
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable + 1, 1) != 0);
    require(winand_guest_jit_invalidate(executable, 1) == 0);
    winand_guest_code_identity first_identity{};
    winand_guest_code_identity second_identity{};
    require(winand_guest_jit_query(executable, 1, &first_identity) == -1);
    require(winand_guest_jit_query(executable + 1, 1, &second_identity) == 0);
    require(winand_guest_jit_invalidate(executable, 2) != 0);
    require(winand_guest_jit_query(executable, 1, &first_identity) == -1);
    require(winand_guest_jit_query(executable + 1, 1, &second_identity) == -1);
    writable[0] = 0xc3;
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable, 1) != 0);
    require(winand_guest_jit_publish(executable + 1, 1) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(winand_guest_jit_query(executable, 1, &identity) == 0);
    require(identity.backing_offset == 0);
    const auto lower_generation = identity.object_generation;
    require(winand_guest_jit_query(executable + 1, 1, &identity) == 0);
    require(identity.backing_offset == 1 && identity.object_generation != lower_generation);
    require(winand_guest_jit_query(executable, 2, &identity) == -1);

    require(munmap(writable, mapping_size) == 0);
    require(munmap(executable, mapping_size) == 0);
    require(close(fd) == 0);
    winand_set_guest_gs_base(previous_gs);
}

void published_dynamic_syscall_uses_the_guest_syscall_gateway() {
    constexpr size_t page_size = 4096;
    constexpr size_t mapping_size = page_size * 2;
    const int fd = memfd_create("wuge-dynamic-syscall", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, mapping_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* executable_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    auto* late_mprotect_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ, MAP_SHARED, fd, 0));
    auto* mixed_generation_mprotect_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED &&
            executable_alias != MAP_FAILED && late_mprotect_alias != MAP_FAILED &&
            mixed_generation_mprotect_alias != MAP_FAILED);
    constexpr std::array<uint8_t, 8> code{
        0xb8, 39, 0x00, 0x00, 0x00, 0x0f, 0x05, 0xc3};
    constexpr size_t second_method_offset = code.size();
    std::copy(code.begin(), code.end(), writable);
    std::copy(code.begin(), code.end(), writable + second_method_offset);

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    const auto generation = winand_guest_jit_publish(executable, page_size);
    require(generation != 0 && executable[5] == 0x0f && executable[6] == 0x0b);
    using GuestGetPid = int (*)();
    require(reinterpret_cast<GuestGetPid>(executable)() == getpid());
    // Only the first page of this two-page alias becomes executable.
    require(mprotect(late_mprotect_alias, page_size, PROT_READ | PROT_EXEC) == 0);
    require(reinterpret_cast<GuestGetPid>(late_mprotect_alias)() == getpid());
    auto* late_executable_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(late_executable_alias != MAP_FAILED);
    require(reinterpret_cast<GuestGetPid>(late_executable_alias)() == getpid());
    winand_guest_jit_set_translator(nullptr);

    // The current alias protector reopens writable views at object scope.
    // Reject a method-sized invalidation while other code in the same object
    // remains published, then retire the complete published page.
    require(winand_guest_jit_invalidate(executable + second_method_offset,
                                       code.size()) == 0);
    winand_guest_code_identity first_identity{};
    winand_guest_code_identity second_identity{};
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == 0);
    require(reinterpret_cast<GuestGetPid>(executable)() == getpid() &&
            reinterpret_cast<GuestGetPid>(executable + second_method_offset)() == getpid());
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == -1);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    std::copy(code.begin(), code.end(), writable + second_method_offset);
    std::copy(code.begin(), code.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    auto second_generation = winand_guest_jit_publish(executable, page_size);
    require(second_generation != 0 && second_generation != generation &&
            executable[second_method_offset + 5] == 0x0f &&
            executable[second_method_offset + 6] == 0x0b);
    winand_guest_jit_set_translator(nullptr);
    winand_guest_code_identity combined_identity{};
    require(winand_guest_jit_query(executable, code.size() * 2, &combined_identity) == 0 &&
            combined_identity.object_generation == second_generation);

    // A one-byte invalidation may not reopen the writable alias while the
    // rest of the translated page remains published.
    require(winand_guest_jit_invalidate(executable + second_method_offset + 6, 1) == 0);
    // A late executable view can reuse the complete translated backing
    // without attempting to translate already rewritten instructions again.
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(mprotect(mixed_generation_mprotect_alias, page_size,
                     PROT_READ | PROT_EXEC) == 0);
    require(!guest_code_raises_unhandled_ud2(mixed_generation_mprotect_alias));
    require(!guest_code_raises_unhandled_ud2(mixed_generation_mprotect_alias +
                                              second_method_offset));
    winand_guest_jit_set_translator(nullptr);
    require(winand_guest_jit_query(executable, code.size() * 2, &combined_identity) == 0);

    // Identity queries must observe only complete published generations while
    // the writer invalidates and republishes the backing object.
    std::atomic<bool> reader_ready{false};
    std::atomic<bool> stop_reader{false};
    std::atomic<bool> reader_failed{false};
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    std::thread reader([&] {
        reader_ready.store(true, std::memory_order_release);
        while (!stop_reader.load(std::memory_order_acquire)) {
            winand_guest_code_identity identity{};
            if (winand_guest_jit_query(executable + second_method_offset,
                                       code.size(), &identity) == 0 &&
                (!identity.object_id || !identity.object_generation)) {
                reader_failed.store(true, std::memory_order_release);
                break;
            }
        }
    });
    while (!reader_ready.load(std::memory_order_acquire)) std::this_thread::yield();
    for (unsigned iteration = 0; iteration < 128; ++iteration) {
        require(winand_guest_jit_invalidate(executable, page_size) != 0);
        std::copy(code.begin(), code.end(), writable);
        std::copy(code.begin(), code.end(), writable + second_method_offset);
        second_generation = winand_guest_jit_publish(executable, page_size);
        require(second_generation != 0);
    }
    stop_reader.store(true, std::memory_order_release);
    reader.join();
    winand_guest_jit_set_translator(nullptr);
    require(!reader_failed.load(std::memory_order_acquire));
    require(winand_guest_jit_generation(
        executable + second_method_offset, code.size()) != 0);

    require(winand_guest_jit_query(executable, code.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == 0);
    require(first_identity.object_id == second_identity.object_id &&
            first_identity.object_generation == second_identity.object_generation &&
            second_identity.object_generation == second_generation);

    require(reinterpret_cast<GuestGetPid>(executable)() == getpid());
    require(reinterpret_cast<GuestGetPid>(executable + second_method_offset)() == getpid());
    require(reinterpret_cast<GuestGetPid>(executable_alias)() == getpid());
    require(reinterpret_cast<GuestGetPid>(executable_alias + second_method_offset)() == getpid());
    require(reinterpret_cast<GuestGetPid>(late_executable_alias)() == getpid());
    require(reinterpret_cast<GuestGetPid>(late_mprotect_alias)() == getpid());
    require(reinterpret_cast<GuestGetPid>(mixed_generation_mprotect_alias)() == getpid());
    require(reinterpret_cast<GuestGetPid>(mixed_generation_mprotect_alias +
                                          second_method_offset)() == getpid());

    // A method-sized invalidation cannot expose a page that still contains
    // another published method for writes.
    require(winand_guest_jit_invalidate(executable, code.size()) == 0);
    require(reinterpret_cast<GuestGetPid>(executable)() == getpid() &&
            reinterpret_cast<GuestGetPid>(executable + second_method_offset)() == getpid());
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(guest_code_raises_unhandled_ud2(executable));
    require(guest_code_raises_unhandled_ud2(executable + second_method_offset));
    require(guest_code_raises_unhandled_ud2(executable_alias));
    require(guest_code_raises_unhandled_ud2(late_executable_alias));
    require(guest_code_raises_unhandled_ud2(late_mprotect_alias));
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == -1);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    constexpr std::array<uint8_t, 6> replacement{0xb8, 42, 0, 0, 0, 0xc3};
    std::copy(replacement.begin(), replacement.end(), writable);
    std::copy(code.begin(), code.end(), writable + second_method_offset);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable, page_size) != 0);
    winand_guest_jit_set_translator(nullptr);
    using GuestConstant = int (*)();
    require(reinterpret_cast<GuestConstant>(executable)() == 42);
    require(reinterpret_cast<GuestGetPid>(executable + second_method_offset)() == getpid());
    require(reinterpret_cast<GuestConstant>(executable_alias)() == 42);
    require(reinterpret_cast<GuestGetPid>(executable_alias + second_method_offset)() == getpid());
    require(reinterpret_cast<GuestConstant>(late_executable_alias)() == 42);
    require(reinterpret_cast<GuestConstant>(late_mprotect_alias)() == 42);
    require(reinterpret_cast<GuestConstant>(mixed_generation_mprotect_alias)() == 42);
    require(winand_guest_jit_query(executable, replacement.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == 0);
    require(first_identity.object_generation == second_identity.object_generation);

    require(winand_guest_jit_invalidate(executable + second_method_offset,
                                        code.size()) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &identity) == 0);
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &identity) == -1);
    require(guest_code_raises_unhandled_ud2(executable + second_method_offset));
    require(guest_code_raises_unhandled_ud2(executable_alias + second_method_offset));
    require(reinterpret_cast<GuestConstant>(executable)() == 42);
    require(munmap(writable, mapping_size) == 0);
    require(munmap(executable, mapping_size) == 0);
    require(munmap(executable_alias, mapping_size) == 0);
    require(munmap(late_executable_alias, mapping_size) == 0);
    require(munmap(late_mprotect_alias, mapping_size) == 0);
    require(munmap(mixed_generation_mprotect_alias, mapping_size) == 0);
    require(close(fd) == 0);
}

std::atomic<bool> lease_guest_entered{false};
std::atomic<bool> lease_guest_return{false};

int blocking_published_guest_target() {
    lease_guest_entered.store(true, std::memory_order_release);
    while (!lease_guest_return.load(std::memory_order_acquire))
        std::this_thread::yield();
    return 73;
}

int throwing_published_guest_target() {
    throw std::runtime_error("generated guest target exception");
}

void invoke_published_guest_code_holds_lease_until_return() {
    constexpr size_t code_length = 12;
    const int fd = memfd_create("wuge-dispatch-lease", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, code_length) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, code_length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, code_length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    constexpr std::array<uint8_t, 12> jump_template{
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
    std::copy(jump_template.begin(), jump_template.end(), writable);
    const auto target = reinterpret_cast<uint64_t>(&blocking_published_guest_target);
    std::memcpy(writable + 2, &target, sizeof(target));
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable, code_length) != 0);
    winand_guest_jit_set_translator(nullptr);

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, code_length, &identity) == 0);
    lease_guest_return.store(true, std::memory_order_release);
    using GuestFunction = int (*)();
    require(winand::guest::InvokePublishedGuestCode(
        executable, code_length,
        reinterpret_cast<GuestFunction>(executable)) == 73);
    lease_guest_return.store(false, std::memory_order_release);
    lease_guest_entered.store(false, std::memory_order_release);
    lease_guest_return.store(false, std::memory_order_release);
    std::atomic<bool> invocation_finished{false};
    int invocation_result = 0;
    std::thread invocation([&] {
        invocation_result = winand::guest::InvokePublishedGuestCode(
            executable, code_length, identity,
            reinterpret_cast<GuestFunction>(executable));
        invocation_finished.store(true, std::memory_order_release);
    });
    while (!lease_guest_entered.load(std::memory_order_acquire))
        std::this_thread::yield();

    std::atomic<bool> invalidation_finished{false};
    std::atomic<bool> invalidation_started{false};
    uint64_t invalidation_generation = 0;
    std::thread invalidation([&] {
        invalidation_started.store(true, std::memory_order_release);
        invalidation_generation = winand_guest_jit_invalidate(executable, code_length);
        invalidation_finished.store(true, std::memory_order_release);
    });
    while (!invalidation_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!invalidation_finished.load(std::memory_order_acquire));
    lease_guest_return.store(true, std::memory_order_release);
    invocation.join();
    invalidation.join();
    require(invocation_finished.load(std::memory_order_acquire) &&
        invocation_result == 73 && invalidation_generation != 0 &&
        invalidation_finished.load(std::memory_order_acquire));

    bool stale_identity_rejected = false;
    try {
        using GuestFunction = int (*)();
        (void)winand::guest::InvokePublishedGuestCode(
            executable, code_length, identity,
            reinterpret_cast<GuestFunction>(executable));
    } catch (const std::runtime_error&) {
        stale_identity_rejected = true;
    }
    require(stale_identity_rejected);

    std::copy(jump_template.begin(), jump_template.end(), writable);
    const auto throwing_target = reinterpret_cast<uint64_t>(
        &throwing_published_guest_target);
    std::memcpy(writable + 2, &throwing_target, sizeof(throwing_target));
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeInPlace);
    require(winand_guest_jit_publish(executable, code_length) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(winand_guest_jit_query(executable, code_length, &identity) == 0);
    bool guest_exception_observed = false;
    try {
        using GuestFunction = int (*)();
        (void)winand::guest::InvokePublishedGuestCode(
            executable, code_length, identity,
            reinterpret_cast<GuestFunction>(executable));
    } catch (const std::runtime_error&) {
        guest_exception_observed = true;
    }
    require(guest_exception_observed &&
        winand_guest_jit_invalidate(executable, code_length) != 0);

    require(munmap(writable, code_length) == 0);
    require(munmap(executable, code_length) == 0);
    require(close(fd) == 0);
}

} // namespace

int main() {
    publication_cache_tracks_translated_instruction_prefix();
    translates_exact_art_thread_load_without_shifting_code();
    translates_other_read_only_absolute_tls_operations_without_resizing();
    rejects_unsupported_guest_operations_before_publishing_bytes();
    rejects_guest_gs_without_partially_translating_the_code_range();
    dynamic_syscalls_are_rewritten_and_reported_to_the_publication_layer();
    translated_instruction_reads_current_windows_thread_slot();
    publication_translates_shared_alias_before_exposure();
    published_dynamic_syscall_uses_the_guest_syscall_gateway();
    invoke_published_guest_code_holds_lease_until_return();
    return 0;
}
