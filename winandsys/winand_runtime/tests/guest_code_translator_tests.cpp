#include "winand/guest_code_translator.h"
#include "winand/invoke_published_guest_code.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"
#include "libc/unistd.h"
#include "libc/errno.h"
#include "libc/guest_code_identity.h"
#include "libc/sys/sendfile.h"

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

unsigned dynamic_guest_call_count = 0;

extern "C" __declspec(noinline) uint64_t dynamic_guest_call_target() {
    ++dynamic_guest_call_count;
    return 0x5a17c0deull;
}

void require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
        ::ExitProcess(3);
    }
}

template <typename F>
void require_rejected(F&& operation) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    ::ExitProcess(3);
}

uint8_t* make_dynamic_executable_shadow(uint8_t* source, size_t length);

void guest_segment_base_operations_use_guest_thread_state() {
    auto* state = winand_guest_thread_state_current();
    require(state != nullptr);
    const auto original_fs = state->guest_fs_base;
    const auto original_gs = state->guest_gs_base;
    const auto fs_generation = state->guest_fs_generation;
    const auto gs_generation = state->guest_gs_generation;
    constexpr uintptr_t first_fs = 0x0000000123456000;
    constexpr uintptr_t second_fs = 0x0000000234567000;
    constexpr uintptr_t first_gs = 0x0000000345678000;
    constexpr uintptr_t second_gs = 0x0000000456789000;
    winand_set_guest_fs_base(first_fs);
    winand_set_guest_gs_base(first_gs);

    constexpr std::array<uint8_t, 6> read_fs_code{
        0xf3, 0x48, 0x0f, 0xae, 0xc0, 0xc3};
    constexpr std::array<uint8_t, 6> read_gs_code{
        0xf3, 0x48, 0x0f, 0xae, 0xc8, 0xc3};
    constexpr std::array<uint8_t, 9> read_fs32_code{
        0xf3, 0x41, 0x0f, 0xae, 0xc0, 0x44, 0x89, 0xc0, 0xc3};
    constexpr std::array<uint8_t, 9> read_gs32_code{
        0xf3, 0x41, 0x0f, 0xae, 0xc8, 0x44, 0x89, 0xc0, 0xc3};
    constexpr std::array<uint8_t, 9> write_fs_code{
        0xf9, 0xf3, 0x48, 0x0f, 0xae, 0xd7, 0x9c, 0x58, 0xc3};
    constexpr std::array<uint8_t, 9> write_fs32_code{
        0x41, 0x89, 0xf8, 0xf3, 0x41, 0x0f, 0xae, 0xd0, 0xc3};
    constexpr std::array<uint8_t, 9> write_gs32_code{
        0x41, 0x89, 0xf8, 0xf3, 0x41, 0x0f, 0xae, 0xd8, 0xc3};
    constexpr std::array<uint8_t, 6> write_gs_code{
        0xf3, 0x48, 0x0f, 0xae, 0xdf, 0xc3};
    const auto translate = [](const auto& code) {
        auto* source = static_cast<uint8_t*>(::VirtualAlloc(nullptr, code.size(),
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        require(source != nullptr);
        std::memcpy(source, code.data(), code.size());
        return make_dynamic_executable_shadow(source, code.size());
    };
    using ReadBase = uintptr_t (__attribute__((sysv_abi)) *)();
    using ReadBase32 = uint32_t (__attribute__((sysv_abi)) *)();
    using WriteFsBase = uintptr_t (__attribute__((sysv_abi)) *)(uintptr_t);
    using WriteBase32 = void (__attribute__((sysv_abi)) *)(uintptr_t);
    using WriteGsBase = void (__attribute__((sysv_abi)) *)(uintptr_t);
    auto* read_fs_shadow = translate(read_fs_code);
    auto* read_gs_shadow = translate(read_gs_code);
    auto* read_fs32_shadow = translate(read_fs32_code);
    auto* read_gs32_shadow = translate(read_gs32_code);
    auto* write_fs_shadow = translate(write_fs_code);
    auto* write_fs32_shadow = translate(write_fs32_code);
    auto* write_gs32_shadow = translate(write_gs32_code);
    auto* write_gs_shadow = translate(write_gs_code);
    const auto read_fs = reinterpret_cast<ReadBase>(read_fs_shadow);
    const auto read_gs = reinterpret_cast<ReadBase>(read_gs_shadow);
    const auto read_fs32 = reinterpret_cast<ReadBase32>(read_fs32_shadow);
    const auto read_gs32 = reinterpret_cast<ReadBase32>(read_gs32_shadow);
    const auto write_fs = reinterpret_cast<WriteFsBase>(write_fs_shadow);
    const auto write_fs32 = reinterpret_cast<WriteBase32>(write_fs32_shadow);
    const auto write_gs32 = reinterpret_cast<WriteBase32>(write_gs32_shadow);
    const auto write_gs = reinterpret_cast<WriteGsBase>(write_gs_shadow);
    const auto actual_fs = read_fs();
    const auto actual_gs = read_gs();
    const auto actual_fs32 = read_fs32();
    const auto actual_gs32 = read_gs32();
    if (actual_fs != first_fs || actual_gs != first_gs ||
        actual_fs32 != static_cast<uint32_t>(first_fs) ||
        actual_gs32 != static_cast<uint32_t>(first_gs)) {
        std::fprintf(stderr, "guest base reads: FS=%llx GS=%llx FS32=%x GS32=%x\n",
            static_cast<unsigned long long>(actual_fs),
            static_cast<unsigned long long>(actual_gs), actual_fs32, actual_gs32);
        require(false);
    }
    const auto flags = write_fs(second_fs);
    require((flags & 1) != 0 && state->guest_fs_base == second_fs &&
            state->guest_fs_generation == fs_generation + 2);
    write_fs32(uint64_t{0x1234567889abcdef});
    require(state->guest_fs_base == 0x89abcdef &&
            state->guest_fs_generation == fs_generation + 3);
    write_gs(second_gs);
    require(state->guest_gs_base == second_gs &&
            state->guest_gs_generation == gs_generation + 2);
    write_gs32(uint64_t{0x12345678fedcba98});
    require(state->guest_gs_base == 0xfedcba98 &&
            state->guest_gs_generation == gs_generation + 3);
    require(winand_guest_thread_state_peek() == state &&
            GetCurrentThreadId() == state->host_tid);

    winand_set_guest_fs_base(original_fs);
    winand_set_guest_gs_base(original_gs);
    ::VirtualFree(read_fs_shadow, 0, MEM_RELEASE);
    ::VirtualFree(read_gs_shadow, 0, MEM_RELEASE);
    ::VirtualFree(read_fs32_shadow, 0, MEM_RELEASE);
    ::VirtualFree(read_gs32_shadow, 0, MEM_RELEASE);
    ::VirtualFree(write_fs_shadow, 0, MEM_RELEASE);
    ::VirtualFree(write_fs32_shadow, 0, MEM_RELEASE);
    ::VirtualFree(write_gs32_shadow, 0, MEM_RELEASE);
    ::VirtualFree(write_gs_shadow, 0, MEM_RELEASE);
}

uint8_t* make_dynamic_executable_shadow(uint8_t* source, size_t length) {
    auto* shadow = static_cast<uint8_t*>(::VirtualAlloc(
        nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(shadow != nullptr);
    std::vector<uint8_t> original(source, source + length);
    std::memcpy(shadow, original.data(), length);
    require(winand::guest::TranslatePublishedGuestCodeToShadow(
        source, shadow, length) == 0);
    require(std::equal(original.begin(), original.end(), source));
    DWORD previous = 0;
    require(::VirtualProtect(shadow, length, PAGE_EXECUTE_READ, &previous) != FALSE);
    require(::FlushInstructionCache(::GetCurrentProcess(), shadow, length) != FALSE);
    ::VirtualFree(source, 0, MEM_RELEASE);
    return shadow;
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
            publication_translator_calls == 2 && observed_publication_instruction_length == 2);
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

void relocates_pc_relative_data_references_for_shadow_code() {
    constexpr uint64_t guest_base = 0x100000;
    constexpr uint64_t shadow_base = 0x200000;
    constexpr std::array<uint8_t, 7> code{
        0x8b, 0x05, 0x1a, 0x00, 0x00, 0x00, // target guest_base + 32
        0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement, guest_base, shadow_base);
    int32_t displacement = 0;
    std::memcpy(&displacement, translated.bytes.data() + 2, sizeof(displacement));
    require(displacement == static_cast<int32_t>(
        guest_base + 32 - (shadow_base + 6)));

    constexpr std::array<uint8_t, 7> internal_branch{
        0xe9, 0x01, 0x00, 0x00, 0x00, 0x90, 0xc3}; // target guest_base + 6
    const auto branch = winand::guest::TranslatePublishedGuestCode(
        internal_branch, test_teb_tls_displacement, guest_base, shadow_base);
    int32_t branch_displacement = 0;
    std::memcpy(&branch_displacement, branch.bytes.data() + 1,
                sizeof(branch_displacement));
    require(branch_displacement == 1);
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
    constexpr std::array<uint8_t, 6> branch_into_instruction{
        0xeb, 0x01, 0x48, 0x89, 0xc0, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            branch_into_instruction, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 5> cross_range_branch{
        0xe9, 0x10, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            cross_range_branch, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 9> unaligned_fs_slot{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x51, 0x00, 0x00, 0x00};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            unaligned_fs_slot, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 5> indexed_gs_access{
        0x65, 0x48, 0x8b, 0x04, 0x08};
    const auto translated_indexed_gs = winand::guest::TranslatePublishedGuestCode(
        indexed_gs_access, test_teb_tls_displacement);
    require(translated_indexed_gs.shadow_instructions.size() == 1 &&
        translated_indexed_gs.shadow_instructions[0].compute_effective_address);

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
    const auto translated_write_fs_base = winand::guest::TranslatePublishedGuestCode(
        write_fs_base, test_teb_tls_displacement);
    require(translated_write_fs_base.shadow_instructions.size() == 1 &&
            translated_write_fs_base.shadow_instructions[0].operation == 12 &&
            translated_write_fs_base.bytes[0] == 0xe9);

    constexpr std::array<uint8_t, 4> short_read_fs_base{0xf3, 0x0f, 0xae, 0xc0};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            short_read_fs_base, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 5> write_fs_base_rsp{0xf3, 0x48, 0x0f, 0xae, 0xd4};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            write_fs_base_rsp, test_teb_tls_displacement);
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

void lowers_supported_guest_gs_operations_to_shadow_thunks() {
    // The first instruction reads a mirrored Bionic FS slot; the second is a
    // guest GS load. Lowering preserves code offsets and records the sidecar
    // instruction for the WUGE shadow-PC registry.
    std::array<uint8_t, 19> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.shadow_instructions.size() == 1 &&
        translated.shadow_instructions[0].site_offset == 9 &&
        translated.shadow_instructions[0].instruction_length == 9 &&
        translated.shadow_instructions[0].operation == 2 &&
        translated.bytes[9] == 0xe9);

    constexpr std::array<uint8_t, 9> gs_store{
        0x65, 0x48, 0x89, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    const auto stored = winand::guest::TranslatePublishedGuestCode(
        gs_store, test_teb_tls_displacement);
    require(stored.shadow_instructions.size() == 1 &&
        stored.shadow_instructions[0].operation == 3 &&
        stored.shadow_instructions[0].register_index == 0);

    constexpr std::array<uint8_t, 7> gs_indexed_load{
        0x65, 0x48, 0x8b, 0x44, 0x48, 0x08, 0xc3};
    const auto indexed_load = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_load, test_teb_tls_displacement);
    require(indexed_load.shadow_instructions.size() == 1 &&
        indexed_load.shadow_instructions[0].operation == 2 &&
        indexed_load.shadow_instructions[0].base_register == 0 &&
        indexed_load.shadow_instructions[0].index_register == 1 &&
        indexed_load.shadow_instructions[0].scale == 2 &&
        indexed_load.shadow_instructions[0].displacement == 8 &&
        indexed_load.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 7> gs_indexed_store{
        0x65, 0x4c, 0x89, 0x44, 0x48, 0x08, 0xc3};
    const auto indexed_store = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_store, test_teb_tls_displacement);
    require(indexed_store.shadow_instructions.size() == 1 &&
        indexed_store.shadow_instructions[0].operation == 3 &&
        indexed_store.shadow_instructions[0].register_index == 8 &&
        indexed_store.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 7> fs_indexed_load{
        0x64, 0x48, 0x8b, 0x44, 0x48, 0x08, 0xc3};
    const auto fs_indexed = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_load, test_teb_tls_displacement);
    require(fs_indexed.shadow_instructions.size() == 1 &&
        fs_indexed.shadow_instructions[0].uses_guest_fs_base &&
        fs_indexed.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 9> gs_load_dword{
        0x65, 0x8b, 0x04, 0x25, 0x58, 0, 0, 0, 0xc3};
    const auto loaded_dword = winand::guest::TranslatePublishedGuestCode(
        gs_load_dword, test_teb_tls_displacement);
    require(loaded_dword.shadow_instructions.size() == 1 &&
        loaded_dword.shadow_instructions[0].operation == 6 &&
        loaded_dword.shadow_instructions[0].register_index == 0);

    constexpr std::array<uint8_t, 9> gs_store_dword{
        0x65, 0x89, 0x0c, 0x25, 0x58, 0, 0, 0, 0xc3};
    const auto stored_dword = winand::guest::TranslatePublishedGuestCode(
        gs_store_dword, test_teb_tls_displacement);
    require(stored_dword.shadow_instructions.size() == 1 &&
        stored_dword.shadow_instructions[0].operation == 7 &&
        stored_dword.shadow_instructions[0].register_index == 1);

    constexpr std::array<uint8_t, 13> gs_store_imm32{
        0x65, 0xc7, 0x04, 0x25, 0x58, 0, 0, 0, 0x78, 0x56, 0x34, 0x12, 0xc3};
    const auto stored_immediate = winand::guest::TranslatePublishedGuestCode(
        gs_store_imm32, test_teb_tls_displacement);
    require(stored_immediate.shadow_instructions.size() == 1 &&
        stored_immediate.shadow_instructions[0].operation == 8 &&
        stored_immediate.shadow_instructions[0].immediate == 0x12345678);

    constexpr std::array<uint8_t, 14> gs_store_imm64{
        0x65, 0x48, 0xc7, 0x04, 0x25, 0x58, 0, 0, 0,
        0x78, 0x56, 0x34, 0x12, 0xc3};
    const auto stored_qword_immediate = winand::guest::TranslatePublishedGuestCode(
        gs_store_imm64, test_teb_tls_displacement);
    require(stored_qword_immediate.shadow_instructions.size() == 1 &&
        stored_qword_immediate.shadow_instructions[0].operation == 10 &&
        stored_qword_immediate.shadow_instructions[0].immediate == 0x12345678);

    constexpr std::array<uint8_t, 12> gs_lock_cmpxchg{
        0x65, 0xf0, 0x44, 0x0f, 0xb1, 0x1c, 0x25, 0x58, 0, 0, 0, 0xc3};
    const auto exchanged = winand::guest::TranslatePublishedGuestCode(
        gs_lock_cmpxchg, test_teb_tls_displacement);
    require(exchanged.shadow_instructions.size() == 1 &&
        exchanged.shadow_instructions[0].operation == 9 &&
        exchanged.shadow_instructions[0].register_index == 11);

    constexpr std::array<uint8_t, 11> gs_lock_cmpxchg_edi{
        0x65, 0xf0, 0x0f, 0xb1, 0x3c, 0x25, 0x58, 0, 0, 0, 0xc3};
    const auto exchanged_edi = winand::guest::TranslatePublishedGuestCode(
        gs_lock_cmpxchg_edi, test_teb_tls_displacement);
    require(exchanged_edi.shadow_instructions.size() == 1 &&
        exchanged_edi.shadow_instructions[0].operation == 9 &&
        exchanged_edi.shadow_instructions[0].register_index == 7);

    constexpr std::array<uint8_t, 13> gs_compare{
        0x65, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 8, 0x0f, 0x94, 0xc0, 0xc3};
    const auto compared = winand::guest::TranslatePublishedGuestCode(
        gs_compare, test_teb_tls_displacement);
    require(compared.shadow_instructions.size() == 1 &&
        compared.shadow_instructions[0].operation == 4 &&
        compared.bytes[0] == 0xe9);

    constexpr std::array<uint8_t, 9> gs_call{
        0x65, 0xff, 0x14, 0x25, 0, 0, 0, 0, 0xc3};
    const auto called = winand::guest::TranslatePublishedGuestCode(
        gs_call, test_teb_tls_displacement);
    require(called.shadow_instructions.size() == 1 &&
        called.shadow_instructions[0].operation == 5 &&
        called.bytes[0] == 0xe9);
}

void executes_dynamic_guest_gs_shadow_thunks() {
    const auto previous_gs = winand_guest_gs_base();
    uint64_t guest_word = 5;
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(&guest_word));

    std::array<uint64_t, 4> indexed_guest_words{0x11, 0x22, 0x33, 0x44};
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(indexed_guest_words.data()));
    constexpr std::array<uint8_t, 13> indexed_load_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx (base offset)
        0x48, 0x89, 0xd1,             // mov rcx, rdx (index)
        0x65, 0x48, 0x8b, 0x44, 0x48, 0x08, // mov rax, gs:[rax+rcx*2+8]
        0xc3};
    auto* indexed_load_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_load_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(indexed_load_function != nullptr);
    std::memcpy(indexed_load_function, indexed_load_code.data(), indexed_load_code.size());
    indexed_load_function = make_dynamic_executable_shadow(
        indexed_load_function, indexed_load_code.size());
    using IndexedLoadFunction = uint64_t (*)(uint64_t, uint64_t);
    require(reinterpret_cast<IndexedLoadFunction>(indexed_load_function)(0, 4) ==
            indexed_guest_words[2]);
    ::VirtualFree(indexed_load_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 20> indexed_load_flags_code{
        0xf9,                         // stc
        0x48, 0x89, 0xc8,             // mov rax, rcx (base offset)
        0x48, 0x89, 0xd1,             // mov rcx, rdx (index)
        0x65, 0x48, 0x8b, 0x44, 0x48, 0x08, // mov rax, gs:[rax+rcx*2+8]
        0x0f, 0x92, 0xc0,             // setb al
        0x0f, 0xb6, 0xc0,             // movzx eax, al
        0xc3};
    auto* indexed_load_flags_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_load_flags_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(indexed_load_flags_function != nullptr);
    std::memcpy(indexed_load_flags_function, indexed_load_flags_code.data(),
                indexed_load_flags_code.size());
    indexed_load_flags_function = make_dynamic_executable_shadow(
        indexed_load_flags_function, indexed_load_flags_code.size());
    require(reinterpret_cast<IndexedLoadFunction>(indexed_load_flags_function)(0, 4) == 1);
    ::VirtualFree(indexed_load_flags_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 13> indexed_store_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx (base offset)
        0x48, 0x89, 0xd1,             // mov rcx, rdx (index)
        0x65, 0x4c, 0x89, 0x44, 0x48, 0x08, // mov gs:[rax+rcx*2+8], r8
        0xc3};
    auto* indexed_store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(indexed_store_function != nullptr);
    std::memcpy(indexed_store_function, indexed_store_code.data(), indexed_store_code.size());
    indexed_store_function = make_dynamic_executable_shadow(
        indexed_store_function, indexed_store_code.size());
    using IndexedStoreFunction = void (*)(uint64_t, uint64_t, uint64_t);
    reinterpret_cast<IndexedStoreFunction>(indexed_store_function)(
        0, 4, 0x123456789abcdef0ull);
    require(indexed_guest_words[2] == 0x123456789abcdef0ull);
    ::VirtualFree(indexed_store_function, 0, MEM_RELEASE);

    const auto previous_fs = winand_guest_thread_state_current()->guest_fs_base;
    winand_set_guest_fs_base(reinterpret_cast<uintptr_t>(indexed_guest_words.data()));
    constexpr std::array<uint8_t, 13> indexed_fs_load_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx (base offset)
        0x48, 0x89, 0xd1,             // mov rcx, rdx (index)
        0x64, 0x48, 0x8b, 0x44, 0x48, 0x08, // mov rax, fs:[rax+rcx*2+8]
        0xc3};
    auto* indexed_fs_load_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_fs_load_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(indexed_fs_load_function != nullptr);
    std::memcpy(indexed_fs_load_function, indexed_fs_load_code.data(),
                indexed_fs_load_code.size());
    indexed_fs_load_function = make_dynamic_executable_shadow(
        indexed_fs_load_function, indexed_fs_load_code.size());
    require(reinterpret_cast<IndexedLoadFunction>(indexed_fs_load_function)(0, 4) ==
            indexed_guest_words[2]);
    ::VirtualFree(indexed_fs_load_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 13> indexed_fs_store_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx (base offset)
        0x48, 0x89, 0xd1,             // mov rcx, rdx (index)
        0x64, 0x4c, 0x89, 0x44, 0x48, 0x08, // mov fs:[rax+rcx*2+8], r8
        0xc3};
    auto* indexed_fs_store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_fs_store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(indexed_fs_store_function != nullptr);
    std::memcpy(indexed_fs_store_function, indexed_fs_store_code.data(),
                indexed_fs_store_code.size());
    indexed_fs_store_function = make_dynamic_executable_shadow(
        indexed_fs_store_function, indexed_fs_store_code.size());
    reinterpret_cast<IndexedStoreFunction>(indexed_fs_store_function)(
        0, 4, 0xfeedfacecafebeefull);
    require(indexed_guest_words[2] == 0xfeedfacecafebeefull);
    ::VirtualFree(indexed_fs_store_function, 0, MEM_RELEASE);
    winand_set_guest_fs_base(previous_fs);

    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(&guest_word));

    constexpr std::array<uint8_t, 16> test_code{
        0x65, 0xf7, 0x04, 0x25, 0, 0, 0, 0, 7, 0, 0, 0,
        0x0f, 0x94, 0xc0, 0xc3};
    auto* test_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        test_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(test_function != nullptr);
    std::memcpy(test_function, test_code.data(), test_code.size());
    test_function = make_dynamic_executable_shadow(test_function, test_code.size());
    using TestFunction = uint8_t (*)();
    const auto test = reinterpret_cast<TestFunction>(test_function);
    require(test() == 0);
    guest_word = 8;
    require(test() == 1);
    ::VirtualFree(test_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 13> compare_code{
        0x65, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 8, 0x0f, 0x94, 0xc0, 0xc3};
    auto* compare_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        compare_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(compare_function != nullptr);
    std::memcpy(compare_function, compare_code.data(), compare_code.size());
    compare_function = make_dynamic_executable_shadow(compare_function, compare_code.size());
    const auto compare = reinterpret_cast<TestFunction>(compare_function);
    guest_word = 5;
    require(compare() == 0);
    guest_word = 8;
    require(compare() == 1);
    ::VirtualFree(compare_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 9> call_code{
        0x65, 0xff, 0x14, 0x25, 0, 0, 0, 0, 0xc3};
    auto* call_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        call_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(call_function != nullptr);
    std::memcpy(call_function, call_code.data(), call_code.size());
    call_function = make_dynamic_executable_shadow(call_function, call_code.size());
    guest_word = reinterpret_cast<uintptr_t>(&dynamic_guest_call_target);
    dynamic_guest_call_count = 0;
    using CallFunction = uint64_t (*)();
    const auto call = reinterpret_cast<CallFunction>(call_function);
    require(call() == 0x5a17c0deull && dynamic_guest_call_count == 1);
    ::VirtualFree(call_function, 0, MEM_RELEASE);

    constexpr uint64_t implicit_r11_value = 0x1122334455667788ull;
    std::array<uint8_t, 20> r11_target_code{
        0x4c, 0x89, 0xd8, 0x49, 0xb9,
        0, 0, 0, 0, 0, 0, 0, 0,
        0x4c, 0x39, 0xc8, 0x0f, 0x94, 0xc0, 0xc3};
    std::memcpy(r11_target_code.data() + 5, &implicit_r11_value,
                sizeof(implicit_r11_value));
    auto* r11_target = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        r11_target_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(r11_target != nullptr);
    std::memcpy(r11_target, r11_target_code.data(), r11_target_code.size());

    std::array<uint8_t, 19> call_preserve_code{
        0x49, 0xbb, 0, 0, 0, 0, 0, 0, 0, 0,
        0x65, 0xff, 0x14, 0x25, 0, 0, 0, 0, 0xc3};
    std::memcpy(call_preserve_code.data() + 2, &implicit_r11_value,
                sizeof(implicit_r11_value));
    auto* call_preserve_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        call_preserve_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(call_preserve_function != nullptr);
    std::memcpy(call_preserve_function, call_preserve_code.data(), call_preserve_code.size());
    call_preserve_function = make_dynamic_executable_shadow(call_preserve_function, call_preserve_code.size());
    guest_word = reinterpret_cast<uintptr_t>(r11_target);
    require(reinterpret_cast<TestFunction>(call_preserve_function)() == 1);
    ::VirtualFree(call_preserve_function, 0, MEM_RELEASE);
    ::VirtualFree(r11_target, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 10> store_code{
        0x65, 0x48, 0x89, 0x0c, 0x25, 0, 0, 0, 0, 0xc3};
    auto* store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(store_function != nullptr);
    std::memcpy(store_function, store_code.data(), store_code.size());
    store_function = make_dynamic_executable_shadow(store_function, store_code.size());
    using StoreFunction = void (*)(uint64_t);
    reinterpret_cast<StoreFunction>(store_function)(0x123456789abcdef0ull);
    require(guest_word == 0x123456789abcdef0ull);
    ::VirtualFree(store_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 9> load_dword_code{
        0x65, 0x8b, 0x04, 0x25, 0, 0, 0, 0, 0xc3};
    auto* load_dword_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        load_dword_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(load_dword_function != nullptr);
    std::memcpy(load_dword_function, load_dword_code.data(), load_dword_code.size());
    load_dword_function = make_dynamic_executable_shadow(load_dword_function, load_dword_code.size());
    using LoadDwordFunction = uint32_t (*)();
    const auto load_dword = reinterpret_cast<LoadDwordFunction>(load_dword_function);
    guest_word = 0x12345678abcdef01ull;
    require(load_dword() == 0xabcdef01u);
    ::VirtualFree(load_dword_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 10> store_dword_code{
        0x65, 0x89, 0x0c, 0x25, 0, 0, 0, 0, 0xc3, 0x90};
    auto* store_dword_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        store_dword_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(store_dword_function != nullptr);
    std::memcpy(store_dword_function, store_dword_code.data(), store_dword_code.size());
    store_dword_function = make_dynamic_executable_shadow(store_dword_function, store_dword_code.size());
    using StoreDwordFunction = void (*)(uint32_t);
    guest_word = 0x123456789abcdef0ull;
    reinterpret_cast<StoreDwordFunction>(store_dword_function)(0x76543210u);
    require(guest_word == 0x1234567876543210ull);
    ::VirtualFree(store_dword_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 13> store_imm32_code{
        0x65, 0xc7, 0x04, 0x25, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12, 0xc3};
    auto* store_imm32_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        store_imm32_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(store_imm32_function != nullptr);
    std::memcpy(store_imm32_function, store_imm32_code.data(), store_imm32_code.size());
    store_imm32_function = make_dynamic_executable_shadow(store_imm32_function, store_imm32_code.size());
    guest_word = 0xdeadbeefcafebabeull;
    reinterpret_cast<void (*)()>(store_imm32_function)();
    require(guest_word == 0xdeadbeef12345678ull);
    ::VirtualFree(store_imm32_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 14> store_imm64_code{
        0x65, 0x48, 0xc7, 0x04, 0x25, 0, 0, 0, 0,
        0x78, 0x56, 0x34, 0x12, 0xc3};
    auto* store_imm64_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        store_imm64_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(store_imm64_function != nullptr);
    std::memcpy(store_imm64_function, store_imm64_code.data(), store_imm64_code.size());
    store_imm64_function = make_dynamic_executable_shadow(store_imm64_function, store_imm64_code.size());
    guest_word = 0;
    reinterpret_cast<void (*)()>(store_imm64_function)();
    require(guest_word == 0x12345678ull);
    ::VirtualFree(store_imm64_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 26> lock_cmpxchg_code{
        0xb8, 5, 0, 0, 0,
        0x41, 0xbb, 8, 0, 0, 0,
        0x65, 0xf0, 0x44, 0x0f, 0xb1, 0x1c, 0x25, 0, 0, 0, 0,
        0x0f, 0x94, 0xc0, 0xc3};
    auto* cmpxchg_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        lock_cmpxchg_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(cmpxchg_function != nullptr);
    std::memcpy(cmpxchg_function, lock_cmpxchg_code.data(), lock_cmpxchg_code.size());
    cmpxchg_function = make_dynamic_executable_shadow(cmpxchg_function, lock_cmpxchg_code.size());
    guest_word = 5;
    require(reinterpret_cast<TestFunction>(cmpxchg_function)() == 1 && guest_word == 8);
    require(reinterpret_cast<TestFunction>(cmpxchg_function)() == 0 && guest_word == 8);
    ::VirtualFree(cmpxchg_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 24> lock_cmpxchg_edi_code{
        0xb8, 5, 0, 0, 0,
        0xbf, 8, 0, 0, 0,
        0x65, 0xf0, 0x0f, 0xb1, 0x3c, 0x25, 0, 0, 0, 0,
        0x0f, 0x94, 0xc0, 0xc3};
    auto* cmpxchg_edi_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        lock_cmpxchg_edi_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(cmpxchg_edi_function != nullptr);
    std::memcpy(cmpxchg_edi_function, lock_cmpxchg_edi_code.data(),
                lock_cmpxchg_edi_code.size());
    cmpxchg_edi_function = make_dynamic_executable_shadow(cmpxchg_edi_function, lock_cmpxchg_edi_code.size());
    guest_word = 5;
    require(reinterpret_cast<TestFunction>(cmpxchg_edi_function)() == 1 && guest_word == 8);
    require(reinterpret_cast<TestFunction>(cmpxchg_edi_function)() == 0 && guest_word == 8);
    ::VirtualFree(cmpxchg_edi_function, 0, MEM_RELEASE);

    winand_set_guest_gs_base(previous_gs);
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
        winand::guest::TranslatePublishedGuestCodeToShadow);
    const auto generation = winand_guest_jit_publish(executable, source.size());
    winand_guest_jit_set_translator(nullptr);
    require(generation != 0 && executable[0] == 0x64);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    require(identity.object_id != 0 && identity.object_generation == generation);
    using ReadTebSlot = uintptr_t (*)();
    require(winand::guest::InvokePublishedGuestCode(
        executable, source.size(), identity,
        reinterpret_cast<ReadTebSlot>(executable)) == expected);

    require(winand_guest_jit_invalidate(executable, source.size()) != 0);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);

    constexpr std::array<uint8_t, 19> unsupported_after_supported{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x65, 0x48, 0x8b, 0x24, 0x08, 0x90, 0x90, 0x90, 0x90, 0xc3};
    std::copy(unsupported_after_supported.begin(), unsupported_after_supported.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, unsupported_after_supported.size()) == 0);
    winand_guest_jit_set_translator(nullptr);
    require(executable[0] == 0x64 && executable[9] == 0x65);
    require(winand_guest_jit_query(executable, unsupported_after_supported.size(), &identity) == -1);

    // Invalidation is range-scoped: a non-overlapping range advances the
    // mapping epoch without retiring the still-current published bytes.
    writable[1] = 0xc3;
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable + 1, 1) != 0);
    require(winand_guest_jit_invalidate(executable, 1) != 0);
    winand_guest_code_identity first_identity{};
    winand_guest_code_identity second_identity{};
    require(winand_guest_jit_query(executable, 1, &first_identity) == -1);
    require(winand_guest_jit_query(executable + 1, 1, &second_identity) == 0);
    require(winand_guest_jit_invalidate(executable + 1, 1) != 0);
    require(winand_guest_jit_query(executable + 1, 1, &second_identity) == -1);
    require(winand_guest_jit_invalidate(executable, 2) != 0);
    require(winand_guest_jit_query(executable, 1, &first_identity) == -1);
    require(winand_guest_jit_query(executable + 1, 1, &second_identity) == -1);
    writable[0] = 0xc3;
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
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

void file_writes_invalidate_published_code_before_mutation() {
    constexpr size_t mapping_size = 4096;
    constexpr std::array<uint8_t, 1> source{0xc3};
    const int fd = memfd_create("wuge-file-write-invalidation", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, mapping_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    writable[0] = source[0];

    winand_guest_code_identity identity{};
    winand_guest_code_lease lease{};
    const auto publish = [&] {
        winand_guest_jit_set_translator(
            winand::guest::TranslatePublishedGuestCodeToShadow);
        const auto generation = winand_guest_jit_publish(executable, source.size());
        winand_guest_jit_set_translator(nullptr);
        require(generation != 0);
        require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    };
    const auto acquire = [&] {
        require(winand_guest_jit_acquire(executable, source.size(), &identity, &lease) == 0);
    };

    publish();
    acquire();
    const uint8_t replacement = 0x90;
    require(pwrite64(fd, &replacement, sizeof(replacement), 0) == -1 && errno == 16);
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    winand_guest_jit_release(&lease);

    require(pwrite64(fd, &replacement, sizeof(replacement), 0) == 1);
    require(writable[0] == replacement);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);

    const int source_fd = memfd_create("wuge-sendfile-source", MFD_CLOEXEC);
    require(source_fd >= 0 && ftruncate(source_fd, mapping_size) == 0);
    require(pwrite64(source_fd, source.data(), source.size(), 0) ==
            static_cast<int64_t>(source.size()));
    publish();
    acquire();
    int64_t source_offset = 0;
    require(sendfile64(fd, source_fd, &source_offset, source.size()) == -1 && errno == 16);
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    winand_guest_jit_release(&lease);

    source_offset = 0;
    require(sendfile64(fd, source_fd, &source_offset, source.size()) ==
            static_cast<int64_t>(source.size()));
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(close(source_fd) == 0);

    publish();
    acquire();
    require(lseek64(fd, 0, SEEK_SET) == 0);
    require(write(fd, source.data(), source.size()) == -1 && errno == 16);
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    winand_guest_jit_release(&lease);

    require(lseek64(fd, 0, SEEK_SET) == 0);
    require(write(fd, source.data(), source.size()) == 1);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);

    publish();
    acquire();
    require(ftruncate(fd, 0) == -1 && errno == 16);
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    winand_guest_jit_release(&lease);

    require(ftruncate(fd, 0) == 0);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(munmap(executable, mapping_size) == 0);
    require(munmap(writable, mapping_size) == 0);
    require(close(fd) == 0);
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
        winand::guest::TranslatePublishedGuestCodeToShadow);
    const auto generation = winand_guest_jit_publish(executable, page_size);
    require(generation != 0 && executable[5] == 0x0f && executable[6] == 0x05);
    using GuestGetPid = int (*)();
    using GuestConstant = int (*)();
    constexpr size_t constant_code_length = 6;
    const auto run_guest_getpid = [&](uint8_t* entry) {
        return winand::guest::InvokePublishedGuestCode(
            entry, code.size(), reinterpret_cast<GuestGetPid>(entry));
    };
    const auto run_guest_constant = [&](uint8_t* entry) {
        return winand::guest::InvokePublishedGuestCode(
            entry, constant_code_length, reinterpret_cast<GuestConstant>(entry));
    };
    require(winand::guest::InvokePublishedGuestCode(
        executable, page_size, reinterpret_cast<GuestGetPid>(executable)) == getpid());
    // Only the first page of this two-page alias becomes executable.
    require(mprotect(late_mprotect_alias, page_size, PROT_READ | PROT_EXEC) == 0);
    require(winand::guest::InvokePublishedGuestCode(late_mprotect_alias, page_size,
        reinterpret_cast<GuestGetPid>(late_mprotect_alias)) == getpid());
    auto* late_executable_alias = static_cast<uint8_t*>(mmap(nullptr, mapping_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(late_executable_alias != MAP_FAILED);
    require(winand::guest::InvokePublishedGuestCode(late_executable_alias, page_size,
        reinterpret_cast<GuestGetPid>(late_executable_alias)) == getpid());
    winand_guest_jit_set_translator(nullptr);

    // Invalidate one method while preserving its neighbor in the same
    // published allocation. The shared page remains sealed until the neighbor
    // is retired as well.
    winand_guest_code_identity first_identity{};
    winand_guest_code_identity second_identity{};
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == 0);
    require(winand_guest_jit_invalidate(executable + second_method_offset,
                                       code.size()) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    require(run_guest_getpid(executable) == getpid());
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == -1);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    std::copy(code.begin(), code.end(), writable + second_method_offset);
    std::copy(code.begin(), code.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    auto second_generation = winand_guest_jit_publish(executable, page_size);
    require(second_generation != 0 && second_generation != generation &&
            executable[second_method_offset + 5] == 0x0f &&
            executable[second_method_offset + 6] == 0x05);
    winand_guest_jit_set_translator(nullptr);
    winand_guest_code_identity combined_identity{};
    require(winand_guest_jit_query(executable, code.size() * 2, &combined_identity) == 0 &&
            combined_identity.object_generation == second_generation);

    // A one-byte invalidation removes the method range containing that byte;
    // the neighboring method remains dispatchable through its original shadow.
    require(winand_guest_jit_invalidate(executable + second_method_offset + 6, 1) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    require(run_guest_getpid(executable) == getpid());
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    second_generation = winand_guest_jit_publish(executable, page_size);
    winand_guest_jit_set_translator(nullptr);
    require(second_generation != 0);
    require(winand_guest_jit_query(executable, code.size() * 2, &combined_identity) == 0);
    // A late executable view reuses the immutable shadow backing translation.
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(mprotect(mixed_generation_mprotect_alias, page_size,
                     PROT_READ | PROT_EXEC) == 0);
    require(run_guest_getpid(mixed_generation_mprotect_alias) == getpid());
    require(run_guest_getpid(mixed_generation_mprotect_alias +
                             second_method_offset) == getpid());
    winand_guest_jit_set_translator(nullptr);
    require(winand_guest_jit_query(executable, code.size() * 2, &combined_identity) == 0);

    // Identity queries must observe only complete published generations while
    // the writer invalidates and republishes the backing object.
    std::atomic<bool> reader_ready{false};
    std::atomic<bool> stop_reader{false};
    std::atomic<bool> reader_failed{false};
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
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

    require(run_guest_getpid(executable) == getpid());
    require(run_guest_getpid(executable + second_method_offset) == getpid());
    require(run_guest_getpid(executable_alias) == getpid());
    require(run_guest_getpid(executable_alias + second_method_offset) == getpid());
    require(run_guest_getpid(late_executable_alias) == getpid());
    require(run_guest_getpid(late_mprotect_alias) == getpid());
    require(run_guest_getpid(mixed_generation_mprotect_alias) == getpid());
    require(run_guest_getpid(mixed_generation_mprotect_alias +
                             second_method_offset) == getpid());

    // The first method is retired independently while the second remains
    // valid, even though both occupy one backing object.
    require(winand_guest_jit_invalidate(executable, code.size()) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == -1);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == 0);
    require(run_guest_getpid(executable + second_method_offset) == getpid());
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(winand_guest_jit_query(executable, code.size(), &first_identity) == -1);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == -1);
    constexpr std::array<uint8_t, 6> replacement{0xb8, 42, 0, 0, 0, 0xc3};
    std::copy(replacement.begin(), replacement.end(), writable);
    std::copy(code.begin(), code.end(), writable + second_method_offset);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, page_size) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(run_guest_constant(executable) == 42);
    require(run_guest_getpid(executable + second_method_offset) == getpid());
    require(run_guest_constant(executable_alias) == 42);
    require(run_guest_getpid(executable_alias + second_method_offset) == getpid());
    require(run_guest_constant(late_executable_alias) == 42);
    require(run_guest_constant(late_mprotect_alias) == 42);
    require(run_guest_constant(mixed_generation_mprotect_alias) == 42);
    require(winand_guest_jit_query(executable, replacement.size(), &first_identity) == 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &second_identity) == 0);
    require(first_identity.object_generation == second_identity.object_generation);

    require(winand_guest_jit_invalidate(executable + second_method_offset,
                                        code.size()) != 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &identity) == -1);
    require(winand_guest_jit_query(executable, replacement.size(),
                                   &first_identity) == 0);
    require(winand_guest_jit_invalidate(executable, page_size) != 0);
    require(winand_guest_jit_query(executable + second_method_offset,
                                   code.size(), &identity) == -1);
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
    std::array<uint8_t, code_length> source_snapshot{};
    std::copy(writable, writable + code_length, source_snapshot.begin());
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, code_length) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(std::equal(source_snapshot.begin(), source_snapshot.end(), executable));

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, code_length, &identity) == 0);
    winand_guest_code_lease direct_lease{};
    require(winand_guest_jit_acquire(executable, code_length, &identity,
                                     &direct_lease) == 0);
    auto* shadow_entry = winand_guest_jit_lease_entry(&direct_lease, executable);
    require(shadow_entry != nullptr && shadow_entry != executable);
    winand_guest_jit_release(&direct_lease);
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
        winand::guest::TranslatePublishedGuestCodeToShadow);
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
    try {
        publication_cache_tracks_translated_instruction_prefix();
        guest_segment_base_operations_use_guest_thread_state();
        translates_exact_art_thread_load_without_shifting_code();
        relocates_pc_relative_data_references_for_shadow_code();
        translates_other_read_only_absolute_tls_operations_without_resizing();
        rejects_unsupported_guest_operations_before_publishing_bytes();
        lowers_supported_guest_gs_operations_to_shadow_thunks();
        executes_dynamic_guest_gs_shadow_thunks();
        dynamic_syscalls_are_rewritten_and_reported_to_the_publication_layer();
        translated_instruction_reads_current_windows_thread_slot();
        publication_translates_shared_alias_before_exposure();
        file_writes_invalidate_published_code_before_mutation();
        published_dynamic_syscall_uses_the_guest_syscall_gateway();
        invoke_published_guest_code_holds_lease_until_return();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "guest code translator test failed: %s\n", error.what());
        ::ExitProcess(4);
    }
    return 0;
}
