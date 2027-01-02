#include "winand/guest_code_translator.h"
#include "winand/invoke_published_guest_code.h"
#include "winand/jni_guest_dispatch.h"
#include "libc/link.h"
#include "libc/guest_callback.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"
#include "winand/guest_thread_state.h"
#include "libc/unistd.h"
#include "libc/errno.h"
#include "libc/guest_code_identity.h"
#include "libc/sys/sendfile.h"
#include "winand/mapped_image.h"
#include "winand/dl_backend.h"

#include <Windows.h>
#include <immintrin.h>
#include <array>
#include <cstdint>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <stdexcept>
#include <cstdio>
#include <source_location>
#include <span>
#include <string>
#include <thread>
#include <vector>
#include <chrono>
#include <cstring>

namespace {

__attribute__((target("fsgsbase")))
bool try_read_host_segment_bases(uint64_t* fs_base, uint64_t* gs_base) noexcept {
    __try {
        *fs_base = _readfsbase_u64();
        *gs_base = _readgsbase_u64();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void require(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "%s:%u: check failed\n", location.file_name(), location.line());
        ::ExitProcess(3);
    }
}

template <typename F>
void require_rejected(F&& operation,
    std::source_location location = std::source_location::current()) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    std::fprintf(stderr, "%s:%u: operation was not rejected\n",
                 location.file_name(), location.line());
    ::ExitProcess(3);
}

int BIONIC_CALL native_import_for_wuge_test() noexcept {
    return 42;
}

uint8_t* make_dynamic_executable_shadow(uint8_t* source, size_t length,
    std::source_location location = std::source_location::current());

void guest_segment_base_operations_use_guest_thread_state() {
    auto* state = winand_guest_thread_state_current();
    require(state != nullptr);
    uint64_t host_fs_before = 0;
    uint64_t host_gs_before = 0;
    const bool can_read_host_bases =
        try_read_host_segment_bases(&host_fs_before, &host_gs_before);
    const auto* host_teb_before = NtCurrentTeb();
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
            state->guest_gs_generation == gs_generation + 2 &&
            winand_guest_gs_base() == second_gs);
    write_gs32(uint64_t{0x12345678fedcba98});
    require(state->guest_gs_base == 0xfedcba98 &&
            state->guest_gs_generation == gs_generation + 3 &&
            winand_guest_gs_base() == 0xfedcba98);
    const auto fs_generation_at_boundary = state->guest_fs_generation;
    const auto gs_generation_at_boundary = state->guest_gs_generation;
    {
        const winand::GuestFsScope host_callback_boundary;
        require(host_callback_boundary.active());
        require(state->guest_fs_base == 0x89abcdef &&
                state->guest_gs_base == 0xfedcba98 &&
                state->guest_fs_generation == fs_generation_at_boundary &&
                state->guest_gs_generation == gs_generation_at_boundary);
    }
    require(state->guest_fs_base == 0x89abcdef &&
            state->guest_gs_base == 0xfedcba98 &&
            state->guest_fs_generation == fs_generation_at_boundary &&
            state->guest_gs_generation == gs_generation_at_boundary);
    require(winand_guest_thread_state_peek() == state &&
            GetCurrentThreadId() == state->host_tid);
    require(NtCurrentTeb() == host_teb_before);
    if (can_read_host_bases) {
        uint64_t host_fs_after = 0;
        uint64_t host_gs_after = 0;
        require(try_read_host_segment_bases(&host_fs_after, &host_gs_after));
        require(host_fs_after == host_fs_before && host_gs_after == host_gs_before);
    }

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

uint8_t* make_dynamic_executable_shadow(uint8_t* source, size_t length,
                                         std::source_location location) {
    // These helper snippets exercise FS/GS thunk semantics in isolation. Keep
    // their final host return outside the guest translator: production guest
    // CALL/RET instructions are tested through published generation dispatch.
    size_t return_offset = length;
    for (size_t index = 0; index < length; ++index) {
        if (source[index] == 0xc3) {
            return_offset = index;
            break;
        }
    }
    if (return_offset != length) {
        require(std::all_of(source + return_offset + 1, source + length,
            [](uint8_t byte) { return byte == 0x90; }));
    }
    const size_t translated_source_length = return_offset;
    require(length <= (SIZE_MAX / 2));
    const size_t shadow_capacity = length * 2;
    auto* shadow = static_cast<uint8_t*>(::VirtualAlloc(
        nullptr, shadow_capacity, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(shadow != nullptr);
    std::vector<uint8_t> original(source, source + length);
    std::memcpy(shadow, original.data(), length);
    size_t translated_length = 0;
    require(winand::guest::TranslatePublishedGuestCodeToShadow(
        source, shadow, shadow_capacity, translated_source_length,
        &translated_length) == 0, location);
    require(translated_length >= translated_source_length &&
            translated_length <= shadow_capacity);
    // Standalone snippets never publish a guest range. Discard the staged
    // thunk metadata before the test can recycle this allocation's address.
    winand_unregister_guest_shadow_range(shadow, translated_length);
    if (return_offset != length) shadow[translated_length++] = 0xc3;
    require(std::equal(original.begin(), original.end(), source));
    DWORD previous = 0;
    require(::VirtualProtect(shadow, translated_length, PAGE_EXECUTE_READ, &previous) != FALSE);
    require(::FlushInstructionCache(::GetCurrentProcess(), shadow, translated_length) != FALSE);
    ::VirtualFree(source, 0, MEM_RELEASE);
    return shadow;
}

size_t observed_publication_instruction_length = 0;
unsigned publication_translator_calls = 0;

int record_publication_instruction_length(void*, void*, size_t, size_t length,
                                          size_t* translated_length) {
    *translated_length = length;
    observed_publication_instruction_length = length;
    ++publication_translator_calls;
    constexpr size_t entry[] = {0};
    return winand_guest_jit_record_instruction_entries(entry, 1);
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

void standalone_translation_does_not_publish_thunk_metadata() {
    std::array<uint8_t, 16> thunk{};
    uintptr_t guest_pc = 0;
    require(winand_guest_jit_record_shadow_thunk_range(
                thunk.data(), thunk.size(), 0x1000, thunk.data()) == 1);
    require(!winand_guest_pc_for_shadow(
        reinterpret_cast<uintptr_t>(thunk.data()), &guest_pc, nullptr));
}

uint32_t test_teb_tls_displacement(uint32_t guest_offset) {
    return guest_offset <= 88 && guest_offset % 8 == 0 ? 0x1500 + guest_offset : 0;
}

void translates_call_and_return_to_generation_dispatch_sites() {
    constexpr uint64_t guest_base = 0x100000;
    constexpr uint64_t shadow_base = 0x200000;
    constexpr std::array<uint8_t, 9> code{
        0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00, // call gs:[0x1d8]
        0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, nullptr, guest_base, shadow_base);
    require(translated.bytes.size() == 10 &&
            translated.control_flow_sites.size() == 2 &&
            translated.control_flow_sites[0].instruction_offset == 0 &&
            translated.control_flow_sites[0].shadow_offset == 0 &&
            translated.control_flow_sites[0].kind ==
                winand::guest::GuestControlFlowKind::call &&
            translated.control_flow_sites[1].instruction_offset == 8 &&
            translated.control_flow_sites[1].shadow_offset == 8 &&
            translated.control_flow_sites[1].instruction_length == 1 &&
            translated.control_flow_sites[1].kind ==
                winand::guest::GuestControlFlowKind::return_from_call &&
            translated.bytes[0] == 0x0f && translated.bytes[1] == 0x0b &&
            translated.bytes[8] == 0x0f && translated.bytes[9] == 0x0b &&
            translated.pc_map.size() == 2 &&
            translated.pc_map[1].shadow_length == 2 &&
            translated.pc_map[1].guest_length == 1 &&
            !translated.pc_map[1].linear);
}

void translates_indirect_jump_to_generation_dispatch_site() {
    constexpr uint64_t guest_base = 0x100000;
    constexpr uint64_t shadow_base = 0x200000;
    constexpr std::array<uint8_t, 4> code{0xff, 0xe0, 0x90, 0xc3}; // jmp rax
    const auto decoded = winand::guest::DecodeGuestCode(code, guest_base);
    winand::guest::GuestInstructionSemantics semantics{};
    std::string classification_error;
    require(decoded[0].is_indirect_branch && decoded[0].is_unconditional_branch &&
            winand::guest::ClassifyGuestInstruction(decoded[0], semantics,
                classification_error) &&
            semantics.kind == winand::guest::GuestInstructionKind::control_flow);
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, nullptr, guest_base, shadow_base);
    require(translated.control_flow_sites.size() == 2 &&
            translated.control_flow_sites[0].instruction_offset == 0 &&
            translated.control_flow_sites[0].shadow_offset == 0 &&
            translated.control_flow_sites[0].kind ==
                winand::guest::GuestControlFlowKind::indirect_jump &&
            translated.control_flow_sites[1].instruction_offset == 3 &&
            translated.control_flow_sites[1].kind ==
                winand::guest::GuestControlFlowKind::return_from_call &&
            translated.bytes.size() == 5 && translated.bytes[0] == 0x0f &&
            translated.bytes[1] == 0x0b && translated.bytes[2] == 0x90 &&
            translated.pc_map.size() == 3 && !translated.pc_map[0].linear);
}

void routes_absolute_fs_moves_through_guest_state() {
    constexpr std::array<uint8_t, 10> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.translated_thread_accesses == 0);
    require(translated.bytes.size() == code.size() + 1);
    require(translated.shadow_instructions.size() == 1 &&
            translated.shadow_instructions[0].uses_guest_fs_base &&
            translated.shadow_instructions[0].displacement == 0x58 &&
            std::equal(code.begin(), code.end() - 1, translated.bytes.begin()) &&
            translated.bytes[code.size() - 1] == 0x0f &&
            translated.bytes[code.size()] == 0x0b);

    constexpr std::array<uint8_t, 10> extended_register_code{
        0x64, 0x4c, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto extended = winand::guest::TranslatePublishedGuestCode(
        extended_register_code, test_teb_tls_displacement);
    require(extended.translated_thread_accesses == 0 &&
            extended.shadow_instructions.size() == 1 &&
            extended.shadow_instructions[0].uses_guest_fs_base &&
            std::equal(extended_register_code.begin(),
                       extended_register_code.end() - 1, extended.bytes.begin()) &&
            extended.bytes[9] == 0x0f && extended.bytes[10] == 0x0b);

    constexpr std::array<uint8_t, 19> two_tls_slots{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x64, 0x4c, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_slots = winand::guest::TranslatePublishedGuestCode(
        two_tls_slots, test_teb_tls_displacement);
    require(translated_slots.translated_thread_accesses == 0);
    require(translated_slots.bytes.size() == two_tls_slots.size() + 1);
    require(translated_slots.shadow_instructions.size() == 2 &&
            translated_slots.shadow_instructions[0].uses_guest_fs_base &&
            translated_slots.shadow_instructions[1].uses_guest_fs_base &&
            std::equal(two_tls_slots.begin(), two_tls_slots.end() - 1,
                       translated_slots.bytes.begin()) &&
            translated_slots.bytes[18] == 0x0f &&
            translated_slots.bytes[19] == 0x0b);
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

void routes_absolute_fs_byte_load_and_compare() {
    constexpr std::array<uint8_t, 10> byte_load{
        0x64, 0x0f, 0xb6, 0x04, 0x25, 0x59, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_byte_load = winand::guest::TranslatePublishedGuestCode(
        byte_load, test_teb_tls_displacement);
    require(translated_byte_load.shadow_instructions.size() == 1 &&
            translated_byte_load.shadow_instructions[0].uses_guest_fs_base &&
            translated_byte_load.shadow_instructions[0].displacement == 0x59);

    // cmp rax, qword ptr fs:[0x58] reads the same slot and only writes flags.
    constexpr std::array<uint8_t, 9> compare{
        0x64, 0x48, 0x3b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    const auto translated_compare = winand::guest::TranslatePublishedGuestCode(
        compare, test_teb_tls_displacement);
    require(translated_compare.shadow_instructions.size() == 1 &&
            translated_compare.shadow_instructions[0].uses_guest_fs_base &&
            translated_compare.shadow_instructions[0].displacement == 0x58);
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
    const auto external = winand::guest::TranslatePublishedGuestCode(
        cross_range_branch, test_teb_tls_displacement);
    require(external.bytes.size() >= 2 && external.bytes[0] == 0x0f &&
            external.bytes[1] == 0x0b && external.pc_map.size() == 1 &&
            !external.pc_map.front().linear);

    constexpr std::array<uint8_t, 9> unaligned_fs_slot{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x51, 0x00, 0x00, 0x00};
    const auto translated_unaligned_fs = winand::guest::TranslatePublishedGuestCode(
        unaligned_fs_slot, test_teb_tls_displacement);
    require(translated_unaligned_fs.shadow_instructions.size() == 1 &&
            translated_unaligned_fs.shadow_instructions[0].uses_guest_fs_base);

    constexpr std::array<uint8_t, 5> indexed_gs_access{
        0x65, 0x48, 0x8b, 0x04, 0x08};
    const auto translated_indexed_gs = winand::guest::TranslatePublishedGuestCode(
        indexed_gs_access, test_teb_tls_displacement);
    require(translated_indexed_gs.shadow_instructions.size() == 1 &&
        translated_indexed_gs.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 9> fs_store{
        0x64, 0x48, 0x89, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    const auto translated_fs_store = winand::guest::TranslatePublishedGuestCode(
        fs_store, test_teb_tls_displacement);
    require(translated_fs_store.shadow_instructions.size() == 1 &&
            translated_fs_store.shadow_instructions[0].uses_guest_fs_base);

    constexpr std::array<uint8_t, 4> indexed_fs_load{0x64, 0x48, 0x8b, 0x00};
    const auto translated_indexed_fs = winand::guest::TranslatePublishedGuestCode(
        indexed_fs_load, test_teb_tls_displacement);
    require(translated_indexed_fs.shadow_instructions.size() == 1 &&
            translated_indexed_fs.shadow_instructions[0].uses_guest_fs_base &&
            translated_indexed_fs.shadow_instructions[0].compute_effective_address &&
            translated_indexed_fs.shadow_instructions[0].base_register == 0);

    constexpr std::array<uint8_t, 10> cross_slot_fs_load{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x5c, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_cross_slot_fs = winand::guest::TranslatePublishedGuestCode(
        cross_slot_fs_load, test_teb_tls_displacement);
    require(translated_cross_slot_fs.shadow_instructions.size() == 1 &&
            translated_cross_slot_fs.shadow_instructions[0].uses_guest_fs_base);

    constexpr std::array<uint8_t, 5> write_fs_base{0xf3, 0x48, 0x0f, 0xae, 0xd0};
    const auto translated_write_fs_base = winand::guest::TranslatePublishedGuestCode(
        write_fs_base, test_teb_tls_displacement);
    require(translated_write_fs_base.shadow_instructions.size() == 1 &&
            translated_write_fs_base.shadow_instructions[0].operation == 12 &&
            std::equal(write_fs_base.begin(), write_fs_base.end(),
                       translated_write_fs_base.bytes.begin()));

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
    require(unchanged.bytes.size() == simple.size() + 1 &&
            unchanged.bytes[0] == 0x0f && unchanged.bytes[1] == 0x0b &&
            unchanged.translated_thread_accesses == 0);

    constexpr std::array<uint8_t, 9> valid_fs_load{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    const auto translated_fs_load = winand::guest::TranslatePublishedGuestCode(
        valid_fs_load, nullptr);
    require(translated_fs_load.shadow_instructions.size() == 1 &&
            translated_fs_load.shadow_instructions[0].uses_guest_fs_base);
}

void lowers_supported_guest_gs_operations_to_shadow_thunks() {
    // Both segment loads are lowered through their guest-owned bases. Lowering
    // preserves code offsets and records sidecar instructions for the WUGE
    // shadow-PC registry.
    std::array<uint8_t, 19> code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00,
        0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.shadow_instructions.size() == 2 &&
        translated.shadow_instructions[0].site_offset == 0 &&
        translated.shadow_instructions[0].uses_guest_fs_base &&
        translated.shadow_instructions[1].site_offset == 9 &&
        !translated.shadow_instructions[1].uses_guest_fs_base &&
        translated.shadow_instructions[1].instruction_length == 9 &&
        translated.shadow_instructions[1].operation == 2 &&
        std::equal(code.begin(), code.end() - 1, translated.bytes.begin()) &&
        translated.bytes[18] == 0x0f && translated.bytes[19] == 0x0b);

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

    constexpr std::array<uint8_t, 8> fs_addr32_indexed_load{
        0x67, 0x64, 0x48, 0x8b, 0x44, 0xb7, 0x10, 0xc3};
    const auto fs_addr32 = winand::guest::TranslatePublishedGuestCode(
        fs_addr32_indexed_load, test_teb_tls_displacement);
    require(fs_addr32.shadow_instructions.size() == 1 &&
        fs_addr32.shadow_instructions[0].uses_guest_fs_base &&
        fs_addr32.shadow_instructions[0].address_width_bits == 32 &&
        fs_addr32.shadow_instructions[0].base_register == 7 &&
        fs_addr32.shadow_instructions[0].index_register == 6 &&
        fs_addr32.shadow_instructions[0].scale == 4 &&
        fs_addr32.shadow_instructions[0].displacement == 0x10);

    constexpr std::array<uint8_t, 7> gs_addr32_indexed_push{
        0x67, 0x65, 0xff, 0x74, 0xb7, 0x10, 0xc3};
    const auto gs_addr32_push = winand::guest::TranslatePublishedGuestCode(
        gs_addr32_indexed_push, test_teb_tls_displacement);
    require(gs_addr32_push.shadow_instructions.size() == 1 &&
        !gs_addr32_push.shadow_instructions[0].uses_guest_fs_base &&
        gs_addr32_push.shadow_instructions[0].operation == 18 &&
        gs_addr32_push.shadow_instructions[0].address_width_bits == 32 &&
        gs_addr32_push.shadow_instructions[0].base_register == 7 &&
        gs_addr32_push.shadow_instructions[0].index_register == 6 &&
        gs_addr32_push.shadow_instructions[0].compute_effective_address);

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
        exchanged.shadow_instructions[0].operation == static_cast<uint8_t>(
            winand::guest::GuestShadowOperation::lock_cmpxchg_memory) &&
        exchanged.shadow_instructions[0].access_width == 32 &&
        exchanged.shadow_instructions[0].register_index == 11);

    constexpr std::array<uint8_t, 11> gs_lock_cmpxchg_edi{
        0x65, 0xf0, 0x0f, 0xb1, 0x3c, 0x25, 0x58, 0, 0, 0, 0xc3};
    const auto exchanged_edi = winand::guest::TranslatePublishedGuestCode(
        gs_lock_cmpxchg_edi, test_teb_tls_displacement);
    require(exchanged_edi.shadow_instructions.size() == 1 &&
        exchanged_edi.shadow_instructions[0].operation == static_cast<uint8_t>(
            winand::guest::GuestShadowOperation::lock_cmpxchg_memory) &&
        exchanged_edi.shadow_instructions[0].access_width == 32 &&
        exchanged_edi.shadow_instructions[0].register_index == 7);

    constexpr std::array<uint8_t, 13> gs_compare{
        0x65, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 8, 0x0f, 0x94, 0xc0, 0xc3};
    const auto compared = winand::guest::TranslatePublishedGuestCode(
        gs_compare, test_teb_tls_displacement);
    require(compared.shadow_instructions.size() == 1 &&
        compared.shadow_instructions[0].operation == 4 &&
        std::equal(gs_compare.begin(), gs_compare.end() - 1,
                   compared.bytes.begin()) &&
        compared.bytes[12] == 0x0f && compared.bytes[13] == 0x0b);

    constexpr std::array<uint8_t, 10> gs_compare_register{
        0x65, 0x48, 0x39, 0x0c, 0x25, 0, 0, 0, 0, 0xc3};
    const auto compared_register = winand::guest::TranslatePublishedGuestCode(
        gs_compare_register, test_teb_tls_displacement);
    require(compared_register.shadow_instructions.size() == 1 &&
        compared_register.shadow_instructions[0].operation == 17 &&
        compared_register.shadow_instructions[0].register_index == 1);

    // Immediate and register compare/test/store operations use the same
    // guest effective-address calculation as MOV, including SIB and disp8.
    constexpr std::array<uint8_t, 10> fs_indexed_store_imm64{
        0x64, 0x48, 0xc7, 0x44, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    const auto indexed_store_immediate = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_store_imm64, test_teb_tls_displacement);
    require(indexed_store_immediate.shadow_instructions.size() == 1 &&
        indexed_store_immediate.shadow_instructions[0].operation == 10 &&
        indexed_store_immediate.shadow_instructions[0].immediate == 0x12345678 &&
        indexed_store_immediate.shadow_instructions[0].base_register == 0 &&
        indexed_store_immediate.shadow_instructions[0].index_register == 1 &&
        indexed_store_immediate.shadow_instructions[0].scale == 2 &&
        indexed_store_immediate.shadow_instructions[0].displacement == 8 &&
        indexed_store_immediate.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 10> gs_indexed_test_imm32{
        0x65, 0x48, 0xf7, 0x44, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    const auto indexed_test_immediate = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_test_imm32, test_teb_tls_displacement);
    require(indexed_test_immediate.shadow_instructions.size() == 1 &&
        indexed_test_immediate.shadow_instructions[0].operation == 1 &&
        indexed_test_immediate.shadow_instructions[0].immediate == 0x12345678 &&
        indexed_test_immediate.shadow_instructions[0].access_width == 64 &&
        indexed_test_immediate.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 7> gs_indexed_compare_imm8{
        0x65, 0x48, 0x83, 0x7c, 0x48, 0x08, 0x08};
    const auto indexed_compare_imm8 = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_compare_imm8, test_teb_tls_displacement);
    require(indexed_compare_imm8.shadow_instructions.size() == 1 &&
        indexed_compare_imm8.shadow_instructions[0].operation == 4 &&
        indexed_compare_imm8.shadow_instructions[0].immediate == 8 &&
        indexed_compare_imm8.shadow_instructions[0].displacement == 8 &&
        indexed_compare_imm8.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 10> fs_indexed_compare_imm32{
        0x64, 0x48, 0x81, 0x7c, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    const auto indexed_compare_imm32 = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_compare_imm32, test_teb_tls_displacement);
    require(indexed_compare_imm32.shadow_instructions.size() == 1 &&
        indexed_compare_imm32.shadow_instructions[0].operation == 27 &&
        indexed_compare_imm32.shadow_instructions[0].immediate == 0x12345678 &&
        indexed_compare_imm32.shadow_instructions[0].access_width == 64 &&
        indexed_compare_imm32.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 6> fs_indexed_compare_register{
        0x64, 0x48, 0x39, 0x4c, 0x48, 0x08};
    const auto indexed_compare_register = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_compare_register, test_teb_tls_displacement);
    require(indexed_compare_register.shadow_instructions.size() == 1 &&
        indexed_compare_register.shadow_instructions[0].operation == 17 &&
        indexed_compare_register.shadow_instructions[0].register_index == 1 &&
        indexed_compare_register.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 6> gs_indexed_test_register{
        0x65, 0x48, 0x85, 0x4c, 0x48, 0x08};
    const auto indexed_test_register = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_test_register, test_teb_tls_displacement);
    require(indexed_test_register.shadow_instructions.size() == 1 &&
        indexed_test_register.shadow_instructions[0].operation == 28 &&
        indexed_test_register.shadow_instructions[0].register_index == 1 &&
        indexed_test_register.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 7> fs_indexed_add_imm8{
        0x64, 0x48, 0x83, 0x44, 0x48, 0x08, 0x7f};
    const auto indexed_add_immediate = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_add_imm8, test_teb_tls_displacement);
    require(indexed_add_immediate.shadow_instructions.size() == 1 &&
        indexed_add_immediate.shadow_instructions[0].operation == 29 &&
        indexed_add_immediate.shadow_instructions[0].immediate == 0x7f &&
        indexed_add_immediate.shadow_instructions[0].access_width == 64 &&
        indexed_add_immediate.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 10> gs_indexed_sub_imm32{
        0x65, 0x48, 0x81, 0x6c, 0x48, 0x08,
        0x78, 0x56, 0x34, 0x12};
    const auto indexed_sub_immediate = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_sub_imm32, test_teb_tls_displacement);
    require(indexed_sub_immediate.shadow_instructions.size() == 1 &&
        indexed_sub_immediate.shadow_instructions[0].operation == 36 &&
        indexed_sub_immediate.shadow_instructions[0].immediate == 0x12345678 &&
        indexed_sub_immediate.shadow_instructions[0].access_width == 64);

    constexpr std::array<uint8_t, 6> fs_indexed_xor_register{
        0x64, 0x48, 0x31, 0x4c, 0x48, 0x08};
    const auto indexed_xor_register = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_xor_register, test_teb_tls_displacement);
    require(indexed_xor_register.shadow_instructions.size() == 1 &&
        indexed_xor_register.shadow_instructions[0].operation == 43 &&
        indexed_xor_register.shadow_instructions[0].register_index == 1 &&
        indexed_xor_register.shadow_instructions[0].access_width == 64);

    constexpr std::array<uint8_t, 6> gs_indexed_or_register{
        0x65, 0x48, 0x09, 0x4c, 0x48, 0x08};
    const auto indexed_or_register = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_or_register, test_teb_tls_displacement);
    require(indexed_or_register.shadow_instructions.size() == 1 &&
        indexed_or_register.shadow_instructions[0].operation == 40 &&
        indexed_or_register.shadow_instructions[0].register_index == 1);

    constexpr std::array<uint8_t, 5> fs_indexed_and_register{
        0x64, 0x21, 0x4c, 0x48, 0x08};
    const auto indexed_and_register = winand::guest::TranslatePublishedGuestCode(
        fs_indexed_and_register, test_teb_tls_displacement);
    require(indexed_and_register.shadow_instructions.size() == 1 &&
        indexed_and_register.shadow_instructions[0].operation == 41 &&
        indexed_and_register.shadow_instructions[0].register_index == 1 &&
        indexed_and_register.shadow_instructions[0].access_width == 32);

    constexpr std::array<uint8_t, 6> gs_indexed_add_r9{
        0x65, 0x4d, 0x01, 0x4c, 0x48, 0x08};
    const auto indexed_add_r9 = winand::guest::TranslatePublishedGuestCode(
        gs_indexed_add_r9, test_teb_tls_displacement);
    require(indexed_add_r9.shadow_instructions.size() == 1 &&
        indexed_add_r9.shadow_instructions[0].operation == 39 &&
        indexed_add_r9.shadow_instructions[0].register_index == 9);

    constexpr std::array<uint8_t, 8> fs_addr32_indexed_add_imm8{
        0x67, 0x64, 0x48, 0x83, 0x44, 0xb7, 0x10, 0x7f};
    const auto addr32_add_immediate = winand::guest::TranslatePublishedGuestCode(
        fs_addr32_indexed_add_imm8, test_teb_tls_displacement);
    require(addr32_add_immediate.shadow_instructions.size() == 1 &&
        addr32_add_immediate.shadow_instructions[0].operation == 29 &&
        addr32_add_immediate.shadow_instructions[0].address_width_bits == 32 &&
        addr32_add_immediate.shadow_instructions[0].access_width == 64 &&
        addr32_add_immediate.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 11> fs_addr32_indexed_store_imm32{
        0x67, 0x64, 0xc7, 0x44, 0xb7, 0x10,
        0x78, 0x56, 0x34, 0x12, 0x90};
    const auto addr32_store_immediate = winand::guest::TranslatePublishedGuestCode(
        fs_addr32_indexed_store_imm32, test_teb_tls_displacement);
    require(addr32_store_immediate.shadow_instructions.size() == 1 &&
        addr32_store_immediate.shadow_instructions[0].operation == 8 &&
        addr32_store_immediate.shadow_instructions[0].address_width_bits == 32 &&
        addr32_store_immediate.shadow_instructions[0].base_register == 7 &&
        addr32_store_immediate.shadow_instructions[0].index_register == 6 &&
        addr32_store_immediate.shadow_instructions[0].scale == 4 &&
        addr32_store_immediate.shadow_instructions[0].compute_effective_address);

    constexpr std::array<uint8_t, 10> gs_load_word{
        0x65, 0x0f, 0xb7, 0x04, 0x25, 0, 0, 0, 0, 0xc3};
    const auto loaded_word = winand::guest::TranslatePublishedGuestCode(
        gs_load_word, test_teb_tls_displacement);
    require(loaded_word.shadow_instructions.size() == 1 &&
        loaded_word.shadow_instructions[0].operation == 15 &&
        loaded_word.shadow_instructions[0].register_index == 0);

    constexpr std::array<uint8_t, 10> gs_store_word{
        0x65, 0x66, 0x89, 0x0c, 0x25, 0, 0, 0, 0, 0xc3};
    const auto stored_word = winand::guest::TranslatePublishedGuestCode(
        gs_store_word, test_teb_tls_displacement);
    require(stored_word.shadow_instructions.size() == 1 &&
        stored_word.shadow_instructions[0].operation == 16 &&
        stored_word.shadow_instructions[0].register_index == 1);

    constexpr std::array<uint8_t, 10> gs_push{
        0x65, 0xff, 0x34, 0x25, 0, 0, 0, 0, 0x58, 0xc3};
    const auto pushed = winand::guest::TranslatePublishedGuestCode(
        gs_push, test_teb_tls_displacement);
    require(pushed.shadow_instructions.size() == 1 &&
        pushed.shadow_instructions[0].operation == 18 &&
        pushed.shadow_instructions[0].instruction_length == 8);

    constexpr std::array<uint8_t, 9> gs_call{
        0x65, 0xff, 0x14, 0x25, 0, 0, 0, 0, 0xc3};
    const auto translated_gs_call = winand::guest::TranslatePublishedGuestCode(
        gs_call, test_teb_tls_displacement);
    require(translated_gs_call.control_flow_sites.size() == 2 &&
        translated_gs_call.control_flow_sites[0].kind ==
            winand::guest::GuestControlFlowKind::call &&
        translated_gs_call.control_flow_sites[1].kind ==
            winand::guest::GuestControlFlowKind::return_from_call);

    constexpr std::array<uint8_t, 3> indirect_call{0xff, 0xd0, 0xc3};
    constexpr std::array<uint8_t, 3> indirect_jump{0xff, 0xe0, 0xc3};
    const auto translated_indirect_call =
        winand::guest::TranslatePublishedGuestCode(
            indirect_call, test_teb_tls_displacement);
    require(translated_indirect_call.control_flow_sites.size() == 2 &&
        translated_indirect_call.control_flow_sites[0].kind ==
            winand::guest::GuestControlFlowKind::call);
    const auto translated_indirect_jump =
        winand::guest::TranslatePublishedGuestCode(
            indirect_jump, test_teb_tls_displacement);
    require(translated_indirect_jump.control_flow_sites.size() == 2 &&
        translated_indirect_jump.control_flow_sites[0].kind ==
            winand::guest::GuestControlFlowKind::indirect_jump &&
        translated_indirect_jump.control_flow_sites[1].kind ==
            winand::guest::GuestControlFlowKind::return_from_call);
}

void translates_guest_rsp_as_a_gs_store_source() {
    constexpr std::array<uint8_t, 9> code{
        0x65, 0x48, 0x89, 0x24, 0x25, 0xb0, 0x00, 0x00, 0x00};
    const auto decoded = winand::guest::DecodeGuestCode(code, 0x10000000);
    require(decoded.size() == 1 && decoded.front().length == code.size());

    winand::guest::GuestShadowInstruction semantic{};
    std::string error;
    if (!winand::guest::TranslateGuestSegmentInstruction(
            decoded.front(), semantic, error))
        throw std::runtime_error(error);
    require(semantic.operation == static_cast<uint8_t>(
                winand::guest::GuestShadowOperation::store_qword) &&
            semantic.register_index == 4);

    winand::guest::GuestSegmentTranslation emitted{};
    if (!winand::guest::EmitGuestSegmentInstruction(
            semantic, 0x10000000, 0x10001000, 0, emitted, error))
        throw std::runtime_error(error);
    constexpr std::array<uint8_t, 8> restore_guest_rsp{
        0x48, 0x8d, 0xa4, 0x24, 0x88, 0, 0, 0};
    constexpr std::array<uint8_t, 8> restore_thunk_rsp{
        0x48, 0x8d, 0xa4, 0x24, 0x78, 0xff, 0xff, 0xff};
    const auto contains = [&](const auto& sequence) {
        return std::search(emitted.thunk.begin(), emitted.thunk.end(),
                           sequence.begin(), sequence.end()) != emitted.thunk.end();
    };
    require(contains(restore_guest_rsp) && contains(restore_thunk_rsp));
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

    indexed_guest_words[1] = 0x1020304050607080ull;
    constexpr std::array<uint8_t, 10> absolute_fs_load_code{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x08, 0x00, 0x00, 0x00, 0xc3};
    auto* absolute_fs_load_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        absolute_fs_load_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(absolute_fs_load_function != nullptr);
    std::memcpy(absolute_fs_load_function, absolute_fs_load_code.data(),
                absolute_fs_load_code.size());
    absolute_fs_load_function = make_dynamic_executable_shadow(
        absolute_fs_load_function, absolute_fs_load_code.size());
    using AbsoluteFsLoadFunction = uint64_t (*)();
    const auto absolute_fs_loaded = reinterpret_cast<AbsoluteFsLoadFunction>(absolute_fs_load_function)();
    require(absolute_fs_loaded == indexed_guest_words[1]);
    ::VirtualFree(absolute_fs_load_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 10> absolute_fs_store_code{
        0x64, 0x48, 0x89, 0x0c, 0x25, 0x08, 0x00, 0x00, 0x00, 0xc3};
    auto* absolute_fs_store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        absolute_fs_store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(absolute_fs_store_function != nullptr);
    std::memcpy(absolute_fs_store_function, absolute_fs_store_code.data(),
                absolute_fs_store_code.size());
    absolute_fs_store_function = make_dynamic_executable_shadow(
        absolute_fs_store_function, absolute_fs_store_code.size());
    using AbsoluteFsStoreFunction = void (*)(uint64_t);
    reinterpret_cast<AbsoluteFsStoreFunction>(absolute_fs_store_function)(
        0x8877665544332211ull);
    require(indexed_guest_words[1] == 0x8877665544332211ull);
    ::VirtualFree(absolute_fs_store_function, 0, MEM_RELEASE);

    indexed_guest_words[0] = 1;
    constexpr std::array<uint8_t, 16> absolute_fs_test_code{
        0x64, 0xf7, 0x04, 0x25, 0, 0, 0, 0, 1, 0, 0, 0,
        0x0f, 0x94, 0xc0, 0xc3};
    auto* absolute_fs_test_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        absolute_fs_test_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(absolute_fs_test_function != nullptr);
    std::memcpy(absolute_fs_test_function, absolute_fs_test_code.data(),
                absolute_fs_test_code.size());
    absolute_fs_test_function = make_dynamic_executable_shadow(
        absolute_fs_test_function, absolute_fs_test_code.size());
    using AbsoluteFsTestFunction = uint8_t (*)();
    const auto absolute_fs_test =
        reinterpret_cast<AbsoluteFsTestFunction>(absolute_fs_test_function);
    require(absolute_fs_test() == 0);
    indexed_guest_words[0] = 0;
    require(absolute_fs_test() == 1);
    ::VirtualFree(absolute_fs_test_function, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 25> absolute_fs_store_compare_code{
        0x64, 0xc7, 0x04, 0x25, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12,
        0x64, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 0x78,
        0x0f, 0x94, 0xc0, 0xc3};
    auto* absolute_fs_store_compare_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        absolute_fs_store_compare_code.size(), MEM_RESERVE | MEM_COMMIT,
        PAGE_EXECUTE_READWRITE));
    require(absolute_fs_store_compare_function != nullptr);
    std::memcpy(absolute_fs_store_compare_function,
                absolute_fs_store_compare_code.data(),
                absolute_fs_store_compare_code.size());
    absolute_fs_store_compare_function = make_dynamic_executable_shadow(
        absolute_fs_store_compare_function, absolute_fs_store_compare_code.size());
    using AbsoluteFsStoreCompareFunction = uint8_t (*)();
    const auto absolute_fs_store_compare = reinterpret_cast<AbsoluteFsStoreCompareFunction>(
        absolute_fs_store_compare_function);
    require(absolute_fs_store_compare() == 0 && indexed_guest_words[0] == 0x12345678);
    ::VirtualFree(absolute_fs_store_compare_function, 0, MEM_RELEASE);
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

    guest_word = 0x123456789abcdef0ull;
    constexpr std::array<uint8_t, 10> push_code{
        0x65, 0xff, 0x34, 0x25, 0, 0, 0, 0, 0x58, 0xc3};
    auto* push_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        push_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    require(push_function != nullptr);
    std::memcpy(push_function, push_code.data(), push_code.size());
    push_function = make_dynamic_executable_shadow(push_function, push_code.size());
    using PushFunction = uint64_t (*)();
    require(reinterpret_cast<PushFunction>(push_function)() == guest_word);
    ::VirtualFree(push_function, 0, MEM_RELEASE);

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

void executes_guest_segment_byte_and_sign_extending_moves() {
    auto* const thread = winand_guest_thread_state_current();
    require(thread != nullptr);
    const auto previous_gs = thread->guest_gs_base;
    std::array<uint8_t, 16> bytes{
        0x80, 0x7f, 0x81, 0xff, 0x00, 0x80, 0x00, 0x00,
        0x80, 0x00, 0x00, 0x80, 0, 0, 0, 0};
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(bytes.data()));

    const auto execute = [](const auto& source) {
        auto* code = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
            source.size(), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        require(code != nullptr);
        std::memcpy(code, source.data(), source.size());
        return make_dynamic_executable_shadow(code, source.size());
    };

    constexpr std::array<uint8_t, 11> load_byte_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x8a, 0x00,             // mov al, gs:[rax]
        0x0f, 0xb6, 0xc0,             // movzx eax, al
        0xc3, 0x90};
    auto* load_byte = execute(load_byte_code);
    using ByteLoad = uint64_t (*)(uint64_t);
    require(reinterpret_cast<ByteLoad>(load_byte)(1) == 0x7f);
    ::VirtualFree(load_byte, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 11> store_byte_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x48, 0x89, 0xd1,             // mov rcx, rdx
        0x65, 0x88, 0x08,             // mov gs:[rax], cl
        0xc3, 0x90};
    auto* store_byte = execute(store_byte_code);
    using ByteStore = void (*)(uint64_t, uint64_t);
    reinterpret_cast<ByteStore>(store_byte)(2, 0x5a);
    require(bytes[2] == 0x5a);
    ::VirtualFree(store_byte, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 12> load_word_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x66, 0x8b, 0x00,       // mov ax, word ptr gs:[rax]
        0x0f, 0xb7, 0xc0,             // movzx eax, ax
        0xc3, 0x90};
    auto* load_word = execute(load_word_code);
    require(reinterpret_cast<ByteLoad>(load_word)(4) == 0x8000);
    ::VirtualFree(load_word, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 10> zero_extend_byte_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x0f, 0xb6, 0x00,       // movzx eax, byte ptr gs:[rax]
        0xc3, 0x90, 0x90};
    auto* zero_extend_byte = execute(zero_extend_byte_code);
    require(reinterpret_cast<ByteLoad>(zero_extend_byte)(3) == 0xff);
    ::VirtualFree(zero_extend_byte, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 11> sign_extend_byte_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x48, 0x0f, 0xbe, 0x00, // movsx rax, byte ptr gs:[rax]
        0xc3, 0x90, 0x90};
    auto* sign_extend_byte = execute(sign_extend_byte_code);
    using SignedLoad = int64_t (*)(uint64_t);
    require(reinterpret_cast<SignedLoad>(sign_extend_byte)(3) == -1);
    ::VirtualFree(sign_extend_byte, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 11> sign_extend_word_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x48, 0x0f, 0xbf, 0x00, // movsx rax, word ptr gs:[rax]
        0xc3, 0x90, 0x90};
    auto* sign_extend_word = execute(sign_extend_word_code);
    require(reinterpret_cast<SignedLoad>(sign_extend_word)(4) == -32768);
    ::VirtualFree(sign_extend_word, 0, MEM_RELEASE);

    constexpr std::array<uint8_t, 10> sign_extend_dword_code{
        0x48, 0x89, 0xc8,             // mov rax, rcx
        0x65, 0x48, 0x63, 0x00,       // movsxd rax, dword ptr gs:[rax]
        0xc3, 0x90, 0x90};
    auto* sign_extend_dword = execute(sign_extend_dword_code);
    require(reinterpret_cast<SignedLoad>(sign_extend_dword)(8) == -2147483520ll);
    ::VirtualFree(sign_extend_dword, 0, MEM_RELEASE);

    winand_set_guest_gs_base(previous_gs);
}

void dynamic_syscalls_are_rewritten_and_reported_to_the_publication_layer() {
    constexpr std::array<uint8_t, 8> code{
        0xb8, 39, 0x00, 0x00, 0x00, 0x0f, 0x05, 0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, test_teb_tls_displacement);
    require(translated.bytes.size() == code.size() + 1);
    require(translated.bytes[5] == 0x0f && translated.bytes[6] == 0x0b);
    require(translated.syscall_sites.size() == 1 && translated.syscall_sites[0] == 5);

    constexpr std::array<uint8_t, 4> prefixed_syscall{0x66, 0x0f, 0x05, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            prefixed_syscall, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 3> linux_int80{0xcd, 0x80, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            linux_int80, test_teb_tls_displacement);
    });

    constexpr std::array<uint8_t, 2> int3{0xcc, 0xc3};
    const auto translated_int3 = winand::guest::TranslatePublishedGuestCode(
        int3, test_teb_tls_displacement);
    require(translated_int3.bytes.size() == int3.size() + 1);
    require(translated_int3.bytes[0] == 0xcc &&
            translated_int3.bytes[1] == 0x0f &&
            translated_int3.bytes[2] == 0x0b);

    constexpr std::array<uint8_t, 3> sysenter{0x0f, 0x34, 0xc3};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            sysenter, test_teb_tls_displacement);
    });
}

void short_fs_instruction_expands_and_maps_following_guest_pc() {
    constexpr std::array<uint8_t, 5> source{
        0x66, 0x64, 0x89, 0x21, // mov fs:[rcx], sp (four source bytes)
        0xc3};
    const auto translated = winand::guest::TranslatePublishedGuestCode(
        source, nullptr, 0x100000, 0x200000);
    require(translated.bytes.size() == 7);
    require(translated.pc_map.size() == 2);
    require(translated.pc_map[0].shadow_offset == 0 &&
            translated.pc_map[0].shadow_length == 5 &&
            translated.pc_map[0].guest_offset == 0 &&
            translated.pc_map[0].guest_length == 4 &&
            !translated.pc_map[0].linear);
    require(translated.pc_map[1].shadow_offset == 5 &&
            translated.pc_map[1].shadow_length == 2 &&
            translated.pc_map[1].guest_offset == 4 &&
            translated.pc_map[1].guest_length == 1 &&
            !translated.pc_map[1].linear);

    constexpr std::array<uint8_t, 12> syscall_after_short_fs{
        0x66, 0x64, 0x89, 0x21, // four-byte FS store expands to five shadow bytes
        0xb8, 39, 0, 0, 0,      // mov eax, getpid
        0x0f, 0x05,             // guest SYSCALL
        0xc3};
    const auto relocated = winand::guest::TranslatePublishedGuestCode(
        syscall_after_short_fs, nullptr, 0x300000, 0x400000);
    require(relocated.bytes.size() == syscall_after_short_fs.size() + 2);
    require(relocated.syscall_sites.size() == 1 &&
            relocated.syscall_sites.front() == 9);
    require(relocated.pc_map.size() == 4);
    require(relocated.pc_map[2].shadow_offset == 10 &&
            relocated.pc_map[2].guest_offset == 9 &&
            !relocated.pc_map[2].linear);

    constexpr std::array<uint8_t, 7> branch_over_short_fs{
        0xeb, 4,                   // jump to RET after the four-byte FS op
        0x66, 0x64, 0x89, 0x21,
        0xc3};
    const auto branched = winand::guest::TranslatePublishedGuestCode(
        branch_over_short_fs, nullptr, 0x500000, 0x600000);
    int32_t promoted_branch_displacement = 0;
    std::memcpy(&promoted_branch_displacement, branched.bytes.data() + 1,
        sizeof(promoted_branch_displacement));
    require(branched.bytes.size() == 12 &&
            branched.bytes[0] == 0xe9 && promoted_branch_displacement == 5 &&
            branched.pc_map.back().shadow_offset == 10 &&
            branched.pc_map.back().guest_offset == 6 &&
            branched.pc_map.back().shadow_length == 2 &&
            !branched.pc_map.back().linear);
}

void published_expanded_code_maps_syscall_and_executes_from_lease() {
    constexpr size_t page_size = 4096;
    constexpr std::array<uint8_t, 12> source{
        0x66, 0x64, 0x89, 0x21, // mov fs:[rcx], sp; expands to five shadow bytes
        0xb8, 39, 0, 0, 0,      // mov eax, getpid
        0x0f, 0x05,             // guest SYSCALL, relocated after expansion
        0xc3};
    const int fd = memfd_create("wuge-expanded-publication", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* code = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && code != MAP_FAILED);
    std::memcpy(writable, source.data(), source.size());
    alignas(8) uint16_t guest_word = 0;
    auto* const thread_state = winand_guest_thread_state_current();
    require(thread_state != nullptr);
    const auto previous_fs = thread_state->guest_fs_base;
    winand_set_guest_fs_base(0);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    const auto generation = winand_guest_jit_publish_code(
        code, page_size, source.size());
    require(generation != 0);

    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(code, source.size(), &identity) == 0 &&
            identity.object_generation == generation);
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire(code, source.size(), &identity, &lease) == 0);
    auto* const shadow_entry = static_cast<uint8_t*>(
        winand_guest_jit_lease_entry(&lease, code));
    require(shadow_entry != nullptr);
    require(winand_guest_jit_lease_entry(&lease, code + 1) == nullptr);
    require(winand_guest_jit_lease_entry(&lease, code + 4) != nullptr);

    uintptr_t mapped_guest_pc = 0;
    require(winand_guest_shadow_location_for_pc(
        reinterpret_cast<uintptr_t>(shadow_entry + 5), &mapped_guest_pc,
        nullptr, nullptr, nullptr, nullptr));
    require(mapped_guest_pc == reinterpret_cast<uintptr_t>(code + 4));

    using GuestFunction = uint64_t (__cdecl *)(uintptr_t);
    const auto process_id = reinterpret_cast<GuestFunction>(shadow_entry)(
        reinterpret_cast<uintptr_t>(&guest_word));
    require(process_id == static_cast<uint64_t>(GetCurrentProcessId()));
    require(guest_word != 0);

    winand_guest_jit_release(&lease);
    winand_set_guest_fs_base(previous_fs);
    require(winand_guest_jit_invalidate(code, page_size) != 0);
    require(munmap(code, page_size) == 0);
    require(munmap(writable, page_size) == 0);
    require(close(fd) == 0);
    winand_guest_jit_set_translator(nullptr);
}

void dynamic_absolute_fs_reads_guest_owned_state() {
    constexpr uintptr_t expected = 0x123456789abcdef0ULL;
    const auto previous_fs = winand_guest_thread_state_current()->guest_fs_base;
    std::array<uint8_t, 0x60> guest_memory{};
    std::memcpy(guest_memory.data() + 0x58, &expected, sizeof(expected));
    winand_set_guest_fs_base(reinterpret_cast<uintptr_t>(guest_memory.data()));
    constexpr std::array<uint8_t, 10> source{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    auto* function = static_cast<uint8_t*>(VirtualAlloc(nullptr, source.size(),
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    require(function != nullptr);
    std::copy(source.begin(), source.end(), function);
    function = make_dynamic_executable_shadow(function, source.size());
    using ReadGuestFs = uintptr_t (*)();
    require(reinterpret_cast<ReadGuestFs>(function)() == expected);
    require(VirtualFree(function, 0, MEM_RELEASE));
    winand_set_guest_fs_base(previous_fs);
}

void executes_indexed_movzx_word_stores_rsp_stores_and_cmpxchg() {
    const auto previous_fs = winand_guest_thread_state_current()->guest_fs_base;
    const auto previous_gs = winand_guest_thread_state_current()->guest_gs_base;
    alignas(8) std::array<uint8_t, 0x80> guest_memory{};
    winand_set_guest_fs_base(reinterpret_cast<uintptr_t>(guest_memory.data()));
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(guest_memory.data()));

    const uint16_t expected_word = 0xbeef;
    std::memcpy(guest_memory.data() + 0x2a, &expected_word, sizeof(expected_word));
    constexpr std::array<uint8_t, 8> indexed_movzx_code{
        0x64, 0x48, 0x0f, 0xb7, 0x44, 0x51, 0x04, 0xc3};
    auto* indexed_movzx_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_movzx_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(indexed_movzx_function != nullptr);
    std::memcpy(indexed_movzx_function, indexed_movzx_code.data(),
                indexed_movzx_code.size());
    indexed_movzx_function = make_dynamic_executable_shadow(
        indexed_movzx_function, indexed_movzx_code.size());
    using IndexedMovzxFunction = uint64_t (*)(uint64_t, uint64_t);
    require(reinterpret_cast<IndexedMovzxFunction>(indexed_movzx_function)(0x20, 3) ==
            expected_word);
    require(::VirtualFree(indexed_movzx_function, 0, MEM_RELEASE));

    constexpr std::array<uint8_t, 8> fs_addr32_indexed_load_code{
        0x67, 0x64, 0x48, 0x8b, 0x44, 0xb7, 0x10, 0xc3};
    auto* fs_addr32_indexed_load_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        fs_addr32_indexed_load_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(fs_addr32_indexed_load_function != nullptr);
    std::memcpy(fs_addr32_indexed_load_function, fs_addr32_indexed_load_code.data(),
                fs_addr32_indexed_load_code.size());
    fs_addr32_indexed_load_function = make_dynamic_executable_shadow(
        fs_addr32_indexed_load_function, fs_addr32_indexed_load_code.size());
    constexpr uint64_t addr32_expected = 0x8877665544332211;
    std::memcpy(guest_memory.data() + 0x20, &addr32_expected, sizeof(addr32_expected));
    using FsAddr32IndexedLoad = uint64_t (__attribute__((sysv_abi)) *)(uint64_t, uint64_t);
    require(reinterpret_cast<FsAddr32IndexedLoad>(fs_addr32_indexed_load_function)(
        0x11111111fffffff0ULL, 0x2222222200000008ULL) == addr32_expected);
    require(::VirtualFree(fs_addr32_indexed_load_function, 0, MEM_RELEASE));

    constexpr std::array<uint8_t, 8> gs_addr32_indexed_push_code{
        0x67, 0x65, 0xff, 0x74, 0xb7, 0x10, 0x58, 0xc3};
    auto* gs_addr32_indexed_push_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        gs_addr32_indexed_push_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(gs_addr32_indexed_push_function != nullptr);
    std::memcpy(gs_addr32_indexed_push_function, gs_addr32_indexed_push_code.data(),
                gs_addr32_indexed_push_code.size());
    gs_addr32_indexed_push_function = make_dynamic_executable_shadow(
        gs_addr32_indexed_push_function, gs_addr32_indexed_push_code.size());
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(guest_memory.data()));
    std::memcpy(guest_memory.data() + 0x20, &addr32_expected, sizeof(addr32_expected));
    using GsAddr32IndexedPush = uint64_t (__attribute__((sysv_abi)) *)(uint64_t, uint64_t);
    require(reinterpret_cast<GsAddr32IndexedPush>(gs_addr32_indexed_push_function)(
        0x11111111fffffff0ULL, 0x2222222200000008ULL) == addr32_expected);
    require(::VirtualFree(gs_addr32_indexed_push_function, 0, MEM_RELEASE));

    constexpr std::array<uint8_t, 8> indexed_word_store_code{
        0x66, 0x64, 0x44, 0x89, 0x44, 0x51, 0x10, 0xc3};
    auto* indexed_word_store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_word_store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(indexed_word_store_function != nullptr);
    std::memcpy(indexed_word_store_function, indexed_word_store_code.data(),
                indexed_word_store_code.size());
    indexed_word_store_function = make_dynamic_executable_shadow(
        indexed_word_store_function, indexed_word_store_code.size());
    using IndexedWordStoreFunction = void (*)(uint64_t, uint64_t, uint64_t);
    reinterpret_cast<IndexedWordStoreFunction>(indexed_word_store_function)(
        0x20, 3, 0xabcd);
    uint16_t stored_word = 0;
    std::memcpy(&stored_word, guest_memory.data() + 0x36, sizeof(stored_word));
    require(stored_word == 0xabcd);
    require(::VirtualFree(indexed_word_store_function, 0, MEM_RELEASE));

    uintptr_t original_rsp = 0;
    constexpr std::array<uint8_t, 8> rsp_word_store_code{
        0x48, 0x89, 0x22,             // mov [rdx], rsp
        0x66, 0x64, 0x89, 0x21,       // mov fs:[rcx], sp
        0xc3};
    auto* rsp_word_store_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        rsp_word_store_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(rsp_word_store_function != nullptr);
    std::memcpy(rsp_word_store_function, rsp_word_store_code.data(),
                rsp_word_store_code.size());
    rsp_word_store_function = make_dynamic_executable_shadow(
        rsp_word_store_function, rsp_word_store_code.size());
    using RspWordStoreFunction = void (*)(uint64_t, uintptr_t*);
    reinterpret_cast<RspWordStoreFunction>(rsp_word_store_function)(0x40, &original_rsp);
    uint16_t stored_sp = 0;
    std::memcpy(&stored_sp, guest_memory.data() + 0x40, sizeof(stored_sp));
    require(original_rsp != 0 && stored_sp == static_cast<uint16_t>(original_rsp));
    require(::VirtualFree(rsp_word_store_function, 0, MEM_RELEASE));

    winand_set_guest_fs_base(0);
    constexpr std::array<uint8_t, 15> fs_rsp_load_code{
        0x64, 0x48, 0x8b, 0x04, 0x24, // mov rax, fs:[rsp]
        0x48, 0x85, 0xc0,             // test rax, rax
        0x0f, 0x95, 0xc0,             // setne al
        0x0f, 0xb6, 0xc0,             // movzx eax, al
        0xc3};
    auto* fs_rsp_load_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        fs_rsp_load_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(fs_rsp_load_function != nullptr);
    std::memcpy(fs_rsp_load_function, fs_rsp_load_code.data(),
                fs_rsp_load_code.size());
    fs_rsp_load_function = make_dynamic_executable_shadow(
        fs_rsp_load_function, fs_rsp_load_code.size());
    using FsRspLoadFunction = uint64_t (*)();
    require(reinterpret_cast<FsRspLoadFunction>(fs_rsp_load_function)() == 1);
    require(::VirtualFree(fs_rsp_load_function, 0, MEM_RELEASE));
    winand_set_guest_fs_base(reinterpret_cast<uintptr_t>(guest_memory.data()));

    constexpr std::array<uint8_t, 20> indexed_lock_cmpxchg_code{
        0xb8, 5, 0, 0, 0,             // mov eax, 5
        0x65, 0xf0, 0x44, 0x0f, 0xb1, 0x44, 0x91, 0x20, // lock cmpxchg [gs:rcx+rdx*4+0x20], r8d
        0x0f, 0x94, 0xc0,             // sete al
        0x0f, 0xb6, 0xc0,             // movzx eax, al
        0xc3};
    auto* indexed_lock_cmpxchg_function = static_cast<uint8_t*>(::VirtualAlloc(nullptr,
        indexed_lock_cmpxchg_code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(indexed_lock_cmpxchg_function != nullptr);
    std::memcpy(indexed_lock_cmpxchg_function, indexed_lock_cmpxchg_code.data(),
                indexed_lock_cmpxchg_code.size());
    indexed_lock_cmpxchg_function = make_dynamic_executable_shadow(
        indexed_lock_cmpxchg_function, indexed_lock_cmpxchg_code.size());
    using IndexedLockCmpxchgFunction = uint32_t (*)(uint64_t, uint64_t, uint32_t);
    uint32_t atomic_word = 5;
    std::memcpy(guest_memory.data() + 0x38, &atomic_word, sizeof(atomic_word));
    const auto cmpxchg = reinterpret_cast<IndexedLockCmpxchgFunction>(
        indexed_lock_cmpxchg_function);
    require(cmpxchg(0x10, 2, 8) == 1);
    std::memcpy(&atomic_word, guest_memory.data() + 0x38, sizeof(atomic_word));
    require(atomic_word == 8);
    require(cmpxchg(0x10, 2, 9) == 0);
    std::memcpy(&atomic_word, guest_memory.data() + 0x38, sizeof(atomic_word));
    require(atomic_word == 8);
    require(::VirtualFree(indexed_lock_cmpxchg_function, 0, MEM_RELEASE));

    winand_set_guest_fs_base(previous_fs);
    winand_set_guest_gs_base(previous_gs);
}

void publication_translates_shared_alias_before_exposure() {
    constexpr size_t mapping_size = 4096;
    constexpr uintptr_t expected = 0x1122334455667788ULL;
    const auto previous_fs = winand_guest_thread_state_current()->guest_fs_base;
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
    std::memcpy(writable + 0x58, &expected, sizeof(expected));
    winand_set_guest_fs_base(reinterpret_cast<uintptr_t>(executable));

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    const auto generation = winand_guest_jit_publish(executable, source.size());
    winand_guest_jit_set_translator(nullptr);
    require(generation != 0 && executable[0] == 0x64);
    winand_guest_code_identity identity{};
    require(winand_guest_jit_query(executable, source.size(), &identity) == 0);
    require(identity.object_id != 0 && identity.object_generation == generation);
    using ReadGuestFs = uintptr_t (*)();
    require(winand::guest::InvokePublishedGuestCode(
        executable, source.size(), identity,
        reinterpret_cast<ReadGuestFs>(executable)) == expected);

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

    constexpr std::array<uint8_t, 3> unresolved_indirect_call{0xff, 0xd0, 0xc3};
    std::copy(unresolved_indirect_call.begin(), unresolved_indirect_call.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    const auto call_generation = winand_guest_jit_publish(
        executable, unresolved_indirect_call.size());
    winand_guest_jit_set_translator(nullptr);
    require(call_generation != 0);
    require(std::equal(unresolved_indirect_call.begin(), unresolved_indirect_call.end(),
                       executable));
    require(winand_guest_jit_query(executable, unresolved_indirect_call.size(),
            &identity) == 0 && identity.object_generation == call_generation);
    require(winand_guest_jit_invalidate(executable,
        unresolved_indirect_call.size()) != 0);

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
    winand_set_guest_fs_base(previous_fs);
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
    require(pwrite64(fd, &replacement, sizeof(replacement), 0) == 1);
    require(writable[0] == replacement);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(winand_guest_jit_lease_entry(&lease, executable) == nullptr);
    winand_guest_jit_release(&lease);

    const int source_fd = memfd_create("wuge-sendfile-source", MFD_CLOEXEC);
    require(source_fd >= 0 && ftruncate(source_fd, mapping_size) == 0);
    require(pwrite64(source_fd, source.data(), source.size(), 0) ==
            static_cast<int64_t>(source.size()));
    publish();
    acquire();
    int64_t source_offset = 0;
    require(sendfile64(fd, source_fd, &source_offset, source.size()) ==
            static_cast<int64_t>(source.size()));
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(winand_guest_jit_lease_entry(&lease, executable) == nullptr);
    winand_guest_jit_release(&lease);
    require(close(source_fd) == 0);

    publish();
    acquire();
    require(lseek64(fd, 0, SEEK_SET) == 0);
    require(write(fd, source.data(), source.size()) == 1);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(winand_guest_jit_lease_entry(&lease, executable) == nullptr);
    winand_guest_jit_release(&lease);

    publish();
    acquire();
    require(ftruncate(fd, 0) == 0);
    require(winand_guest_jit_query(executable, source.size(), &identity) == -1);
    require(winand_guest_jit_lease_entry(&lease, executable) == nullptr);
    winand_guest_jit_release(&lease);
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
    constexpr std::array<uint8_t, 8> replacement{
        0xb8, 42, 0, 0, 0, 0xc3, 0x90, 0x90};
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

volatile LONG lease_guest_state = 0;

struct IndirectTargetReaderFixture {
    uint64_t expected_address;
    uint64_t target;
};

bool read_indirect_target_fixture(uint64_t guest_address, uint64_t& target,
                                  void* context) {
    const auto& fixture = *static_cast<const IndirectTargetReaderFixture*>(context);
    if (guest_address != fixture.expected_address) return false;
    target = fixture.target;
    return true;
}

void invoke_published_guest_code_holds_lease_until_return() {
    constexpr size_t code_length = 28;
    const int fd = memfd_create("wuge-dispatch-lease", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, code_length) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, code_length,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, code_length,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    // Publish an indirect-call-free guest function. XCHG publishes state 1;
    // the loop returns only after the host changes it to state 2.
    constexpr std::array<uint8_t, code_length> blocking_code{
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
        0xb9, 1, 0, 0, 0,
        0x87, 0x08,
        0x83, 0x38, 2,
        0x75, 0xfb,
        0xb8, 73, 0, 0, 0,
        0xc3};
    const auto state_address = reinterpret_cast<uint64_t>(&lease_guest_state);
    std::memcpy(writable, blocking_code.data(), blocking_code.size());
    std::memcpy(writable + 2, &state_address, sizeof(state_address));
    InterlockedExchange(&lease_guest_state, 0);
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
    using GuestFunction = int (*)();
    std::atomic<bool> invocation_finished{false};
    int invocation_result = 0;
    std::thread invocation([&] {
        invocation_result = winand::guest::InvokePublishedGuestCode(
            executable, code_length, identity,
            reinterpret_cast<GuestFunction>(executable));
        invocation_finished.store(true, std::memory_order_release);
    });
    while (InterlockedCompareExchange(&lease_guest_state, 0, 0) != 1)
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
    InterlockedExchange(&lease_guest_state, 2);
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

    constexpr std::array<uint8_t, 6> return_73{0xb8, 73, 0, 0, 0, 0xc3};
    std::copy(return_73.begin(), return_73.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish_code(executable, code_length,
        return_73.size()) != 0);
    winand_guest_jit_set_translator(nullptr);
    require(winand_guest_jit_query(executable, return_73.size(), &identity) == 0);
    require(winand::guest::InvokePublishedGuestCode(
        executable, return_73.size(), identity,
        reinterpret_cast<GuestFunction>(executable)) == 73);
    require(winand_guest_jit_invalidate(executable, code_length) != 0);

    require(munmap(writable, code_length) == 0);
    require(munmap(executable, code_length) == 0);
    require(close(fd) == 0);
}

void indirect_call_operand_resolves_and_leases_current_generation() {
    constexpr size_t page_size = 4096;
    constexpr std::array<uint8_t, 6> target_code{
        0xb8, 73, 0, 0, 0, 0xc3}; // mov eax, 73; ret
    const int fd = memfd_create("wuge-indirect-call-target", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);
    std::copy(target_code.begin(), target_code.end(), writable);

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, target_code.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    constexpr std::array<uint8_t, 2> indirect_call_bytes{0xff, 0xd3}; // call rbx
    const auto indirect_call = winand::guest::DecodeGuestInstruction(
        indirect_call_bytes, 0x14000000);
    winand::guest::GuestRegisterContext registers{};
    registers.general[3] = reinterpret_cast<uintptr_t>(executable);
    std::string error;
    using GuestFunction = int (__attribute__((sysv_abi)) *)();
    {
        winand::guest::GuestIndirectCallScope call;
        require(winand::guest::BeginGuestIndirectCall(
            indirect_call, registers, 0, 0, nullptr, nullptr, call, error) &&
            error.empty() && call.entry() != nullptr);
        require(reinterpret_cast<GuestFunction>(call.entry())() == 73);
    }

    constexpr std::array<uint8_t, 8> gs_indirect_call_bytes{
        0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00};
    const auto gs_indirect_call = winand::guest::DecodeGuestInstruction(
        gs_indirect_call_bytes, 0x15000000);
    IndirectTargetReaderFixture target_fixture{
        0x100001d8, reinterpret_cast<uintptr_t>(executable)};
    {
        winand::guest::GuestIndirectCallScope call;
        require(winand::guest::BeginGuestIndirectCall(
            gs_indirect_call, registers, 0, 0x10000000,
            read_indirect_target_fixture, &target_fixture, call, error) &&
            error.empty() && call.entry() != nullptr);
        require(reinterpret_cast<GuestFunction>(call.entry())() == 73);
    }

    require(winand_guest_jit_invalidate(executable, target_code.size()) != 0);
    winand::guest::GuestIndirectCallScope stale_call;
    require(!winand::guest::BeginGuestIndirectCall(
        indirect_call, registers, 0, 0, nullptr, nullptr, stale_call, error) &&
        !stale_call && !error.empty());
    require(munmap(writable, page_size) == 0);
    require(munmap(executable, page_size) == 0);
    require(close(fd) == 0);
}

void indirect_call_scope_keeps_target_leased_until_return() {
    constexpr size_t page_size = 4096;
    constexpr size_t function_size = 28;
    const int fd = memfd_create("wuge-indirect-call-lease", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    std::array<uint8_t, function_size> code{
        0x48, 0xb8,                         // movabs rax, &lease_guest_state
        0, 0, 0, 0, 0, 0, 0, 0,
        0xb9, 1, 0, 0, 0,                   // mov ecx, 1
        0x87, 0x08,                         // xchg dword ptr [rax], ecx
        0x83, 0x38, 2,                      // wait: cmp dword ptr [rax], 2
        0x75, 0xfb,                         // jne wait
        0xb8, 73, 0, 0, 0,                 // mov eax, 73
        0xc3};                              // ret
    const auto state_address = reinterpret_cast<uint64_t>(&lease_guest_state);
    std::memcpy(code.data() + 2, &state_address, sizeof(state_address));
    std::copy(code.begin(), code.end(), writable);
    InterlockedExchange(&lease_guest_state, 0);

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, code.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    constexpr std::array<uint8_t, 2> indirect_call_bytes{0xff, 0xd3};
    const auto indirect_call = winand::guest::DecodeGuestInstruction(
        indirect_call_bytes, 0x16000000);
    winand::guest::GuestRegisterContext registers{};
    registers.general[3] = reinterpret_cast<uintptr_t>(executable);
    std::atomic<bool> call_started = false;
    std::atomic<bool> call_finished = false;
    int result = 0;
    std::thread caller([&] {
        winand::guest::GuestIndirectCallScope call;
        std::string error;
        if (!winand::guest::BeginGuestIndirectCall(indirect_call, registers,
                0, 0, nullptr, nullptr, call, error)) {
            std::fprintf(stderr, "indirect call dispatch setup failed: %s\n",
                error.c_str());
            call_finished.store(true, std::memory_order_release);
            return;
        }
        call_started.store(true, std::memory_order_release);
        using GuestFunction = int (__attribute__((sysv_abi)) *)();
        result = reinterpret_cast<GuestFunction>(call.entry())();
        call_finished.store(true, std::memory_order_release);
    });
    while (InterlockedCompareExchange(&lease_guest_state, 0, 0) != 1 &&
           !call_finished.load(std::memory_order_acquire))
        std::this_thread::yield();
    require(call_started.load(std::memory_order_acquire) &&
        InterlockedCompareExchange(&lease_guest_state, 0, 0) == 1);

    std::atomic<bool> invalidation_started = false;
    std::atomic<bool> invalidation_finished = false;
    uint64_t invalidation_generation = 0;
    std::thread invalidator([&] {
        invalidation_started.store(true, std::memory_order_release);
        invalidation_generation = winand_guest_jit_invalidate(
            executable, code.size());
        invalidation_finished.store(true, std::memory_order_release);
    });
    while (!invalidation_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!invalidation_finished.load(std::memory_order_acquire));

    InterlockedExchange(&lease_guest_state, 2);
    caller.join();
    invalidator.join();
    require(call_finished.load(std::memory_order_acquire) && result == 73 &&
        invalidation_generation != 0 &&
        invalidation_finished.load(std::memory_order_acquire));

    winand::guest::GuestIndirectCallScope stale_call;
    std::string error;
    require(!winand::guest::BeginGuestIndirectCall(indirect_call, registers,
            0, 0, nullptr, nullptr, stale_call, error) &&
        !stale_call && !error.empty());
    require(munmap(writable, page_size) == 0);
    require(munmap(executable, page_size) == 0);
    require(close(fd) == 0);
}

void active_generation_call_completes_during_invalidation() {
    constexpr size_t page_size = 4096;
    constexpr size_t function_size = 38;
    const int fd = memfd_create("wuge-active-call-invalidation", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    std::array<uint8_t, function_size> code{
        0x48, 0xb8,                         // movabs rax, &lease_guest_state
        0, 0, 0, 0, 0, 0, 0, 0,
        0xb9, 1, 0, 0, 0,                   // mov ecx, 1
        0x87, 0x08,                         // xchg dword ptr [rax], ecx
        0x83, 0x38, 2,                      // wait: cmp dword ptr [rax], 2
        0x75, 0xfb,                         // jne wait
        0xe8, 5, 0, 0, 0,                   // call callee at guest offset 32
        0xc3,                               // ret to the host adapter
        0x90, 0x90, 0x90, 0x90,
        0xb8, 73, 0, 0, 0, 0xc3};          // callee: mov eax, 73; ret
    const auto state_address = reinterpret_cast<uint64_t>(&lease_guest_state);
    std::memcpy(code.data() + 2, &state_address, sizeof(state_address));
    std::copy(code.begin(), code.end(), writable);
    InterlockedExchange(&lease_guest_state, 0);

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, code.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    std::atomic<bool> caller_started = false;
    std::atomic<bool> caller_finished = false;
    std::atomic<bool> invalidator_started = false;
    std::atomic<bool> invalidator_finished = false;
    int result = 0;
    uint64_t invalidation_generation = 0;
    std::thread caller([&] {
        auto* const entry = winand_guest_jit_call_begin(executable);
        if (!entry) {
            caller_finished.store(true, std::memory_order_release);
            return;
        }
        caller_started.store(true, std::memory_order_release);
        using GuestFunction = int (__attribute__((sysv_abi)) *)();
        result = reinterpret_cast<GuestFunction>(entry)();
        winand_guest_jit_call_end();
        caller_finished.store(true, std::memory_order_release);
    });
    while (InterlockedCompareExchange(&lease_guest_state, 0, 0) != 1 &&
           !caller_finished.load(std::memory_order_acquire))
        std::this_thread::yield();
    require(caller_started.load(std::memory_order_acquire) &&
        InterlockedCompareExchange(&lease_guest_state, 0, 0) == 1);

    std::thread invalidator([&] {
        invalidator_started.store(true, std::memory_order_release);
        invalidation_generation = winand_guest_jit_invalidate(
            executable, code.size());
        invalidator_finished.store(true, std::memory_order_release);
    });
    while (!invalidator_started.load(std::memory_order_acquire))
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!invalidator_finished.load(std::memory_order_acquire));

    // The caller is now inside an active guest generation while retirement is
    // waiting. Its same-generation CALL must resolve and return without needing
    // the registry lock held by the retirement path.
    InterlockedExchange(&lease_guest_state, 2);
    caller.join();
    invalidator.join();
    require(caller_finished.load(std::memory_order_acquire) && result == 73 &&
        invalidation_generation != 0 &&
        invalidator_finished.load(std::memory_order_acquire));
    require(munmap(writable, page_size) == 0 &&
        munmap(executable, page_size) == 0 && close(fd) == 0);
}

void published_gs_call_dispatches_across_generations_and_returns() {
    constexpr size_t page_size = 4096;
    constexpr std::array<uint8_t, 6> callee_source{
        0xb8, 73, 0, 0, 0, 0xc3}; // mov eax, 73; ret
    constexpr std::array<uint8_t, 9> caller_source{
        0x65, 0xff, 0x14, 0x25, 0xd8, 0x01, 0x00, 0x00, // call gs:[0x1d8]
        0xc3};
    const int caller_fd = memfd_create("wuge-control-flow-caller", MFD_CLOEXEC);
    const int callee_fd = memfd_create("wuge-control-flow-callee", MFD_CLOEXEC);
    require(caller_fd >= 0 && callee_fd >= 0 &&
        ftruncate(caller_fd, page_size) == 0 &&
        ftruncate(callee_fd, page_size) == 0);
    auto* caller_writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, caller_fd, 0));
    auto* caller_executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, caller_fd, 0));
    auto* callee_writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, callee_fd, 0));
    auto* callee_executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, callee_fd, 0));
    require(caller_writable != MAP_FAILED && caller_executable != MAP_FAILED &&
        callee_writable != MAP_FAILED && callee_executable != MAP_FAILED);
    std::copy(caller_source.begin(), caller_source.end(), caller_writable);
    std::copy(callee_source.begin(), callee_source.end(), callee_writable);
    const uintptr_t target = reinterpret_cast<uintptr_t>(callee_executable);
    std::memcpy(caller_writable + 0x1d8, &target, sizeof(target));

    auto* const thread = winand_guest_thread_state_current();
    require(thread != nullptr);
    const auto previous_gs = thread->guest_gs_base;
    winand_set_guest_gs_base(reinterpret_cast<uintptr_t>(caller_executable));
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(callee_executable,
                callee_source.size()) != 0 &&
            winand_guest_jit_publish(caller_executable,
                caller_source.size()) != 0);

    auto* const caller_entry = winand_guest_jit_call_begin(caller_executable);
    require(caller_entry != nullptr);
    using GuestFunction = int (__attribute__((sysv_abi)) *)();
    const int result = reinterpret_cast<GuestFunction>(caller_entry)();
    winand_guest_jit_call_end();
    require(result == 73);

    winand_guest_jit_set_translator(nullptr);
    winand_set_guest_gs_base(previous_gs);
    require(winand_guest_jit_invalidate(caller_executable, page_size) != 0 &&
            winand_guest_jit_invalidate(callee_executable, page_size) != 0);
    require(munmap(caller_writable, page_size) == 0 &&
            munmap(caller_executable, page_size) == 0 &&
            munmap(callee_writable, page_size) == 0 &&
            munmap(callee_executable, page_size) == 0 &&
            close(caller_fd) == 0 && close(callee_fd) == 0);
}

void published_indirect_jump_stays_in_its_leased_generation() {
    constexpr size_t page_size = 4096;
    constexpr size_t function_size = 18;
    const int fd = memfd_create("wuge-indirect-jump", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    std::array<uint8_t, function_size> code{
        0x48, 0xb8,                         // movabs rax, target
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xe0,                         // jmp rax
        0xb8, 73, 0, 0, 0,                 // target: mov eax, 73
        0xc3};                              // ret to host adapter
    const uint64_t target = reinterpret_cast<uintptr_t>(executable) + 12;
    std::memcpy(code.data() + 2, &target, sizeof(target));
    std::copy(code.begin(), code.end(), writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, code.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    auto* const entry = winand_guest_jit_call_begin(executable);
    require(entry != nullptr);
    using GuestFunction = int (__attribute__((sysv_abi)) *)();
    const int result = reinterpret_cast<GuestFunction>(entry)();
    winand_guest_jit_call_end();
    require(result == 73);
    require(munmap(writable, page_size) == 0 &&
        munmap(executable, page_size) == 0 && close(fd) == 0);
}

void published_rip_relative_indirect_jump_resolves_guest_got_slot() {
    constexpr size_t page_size = 4096;
    constexpr size_t function_size = 22;
    constexpr size_t got_offset = 64;
    const int fd = memfd_create("wuge-rip-relative-indirect-jump", MFD_CLOEXEC);
    require(fd >= 0 && ftruncate(fd, page_size) == 0);
    auto* writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    auto* executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0));
    require(writable != MAP_FAILED && executable != MAP_FAILED);

    // The branch is an ELF-style RIP-relative GOT jump. The target slot is
    // deliberately outside the translated function range but in mapped guest
    // memory, as it is for a normal .got/.got.plt entry.
    std::array<uint8_t, function_size> code{
        0xff, 0x25, 0x3a, 0, 0, 0,       // jmp qword ptr [rip+0x3a] -> +0x40
        0x90, 0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90, 0x90,
        0xb8, 73, 0, 0, 0,               // target: mov eax, 73
        0xc3};                           // ret
    const uint64_t target = reinterpret_cast<uintptr_t>(executable) + 16;
    std::copy(code.begin(), code.end(), writable);
    std::memcpy(writable + got_offset, &target, sizeof(target));

    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(executable, code.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    auto* const entry = winand_guest_jit_call_begin(executable);
    require(entry != nullptr);
    using GuestFunction = int (__attribute__((sysv_abi)) *)();
    const int result = reinterpret_cast<GuestFunction>(entry)();
    winand_guest_jit_call_end();
    require(result == 73);
    require(munmap(writable, page_size) == 0 &&
        munmap(executable, page_size) == 0 && close(fd) == 0);
}

void published_indirect_jump_transfers_lease_across_generations() {
    constexpr size_t page_size = 4096;
    constexpr size_t caller_size = 12;
    constexpr std::array<uint8_t, 6> callee_source{
        0xb8, 73, 0, 0, 0, // mov eax, 73
        0xc3};             // ret to the original guest caller
    const int caller_fd = memfd_create("wuge-tail-jump-caller", MFD_CLOEXEC);
    const int callee_fd = memfd_create("wuge-tail-jump-callee", MFD_CLOEXEC);
    require(caller_fd >= 0 && callee_fd >= 0 &&
        ftruncate(caller_fd, page_size) == 0 &&
        ftruncate(callee_fd, page_size) == 0);
    auto* caller_writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, caller_fd, 0));
    auto* caller_executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, caller_fd, 0));
    auto* callee_writable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_SHARED, callee_fd, 0));
    auto* callee_executable = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_EXEC, MAP_SHARED, callee_fd, 0));
    require(caller_writable != MAP_FAILED && caller_executable != MAP_FAILED &&
        callee_writable != MAP_FAILED && callee_executable != MAP_FAILED);

    std::array<uint8_t, caller_size> caller_source{
        0x48, 0xb8,                         // movabs rax, target
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xe0};                        // jmp rax
    const uint64_t target = reinterpret_cast<uintptr_t>(callee_executable);
    std::memcpy(caller_source.data() + 2, &target, sizeof(target));
    std::copy(caller_source.begin(), caller_source.end(), caller_writable);
    std::copy(callee_source.begin(), callee_source.end(), callee_writable);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    require(winand_guest_jit_publish(callee_executable,
                callee_source.size()) != 0 &&
            winand_guest_jit_publish(caller_executable,
                caller_source.size()) != 0);
    winand_guest_jit_set_translator(nullptr);

    auto* const entry = winand_guest_jit_call_begin(caller_executable);
    require(entry != nullptr);
    using GuestFunction = int (__attribute__((sysv_abi)) *)();
    const int result = reinterpret_cast<GuestFunction>(entry)();
    winand_guest_jit_call_end();
    require(result == 73);
    require(munmap(caller_writable, page_size) == 0 &&
        munmap(caller_executable, page_size) == 0 &&
        munmap(callee_writable, page_size) == 0 &&
        munmap(callee_executable, page_size) == 0 &&
        close(caller_fd) == 0 && close(callee_fd) == 0);
}

void decodes_jcc_and_dispatches_loop_family() {
    constexpr uint64_t guest_base = 0x100000;
    for (uint8_t condition = 0; condition < 16; ++condition) {
        const uint8_t short_jcc[]{static_cast<uint8_t>(0x70 | condition), 0};
        const auto short_decoded = winand::guest::DecodeGuestInstruction(
            std::span<const uint8_t>(short_jcc, sizeof(short_jcc)), guest_base);
        require(short_decoded.is_conditional_branch &&
            short_decoded.has_condition_code &&
            short_decoded.condition_code == condition);
        winand::guest::GuestInstructionSemantics semantics{};
        std::string error;
        require(winand::guest::ClassifyGuestInstruction(
            short_decoded, semantics, error));
        require(semantics.kind == winand::guest::GuestInstructionKind::control_flow &&
            semantics.control_flow == winand::guest::GuestControlFlowKind::conditional_branch);
        winand::guest::GuestSegmentTranslation emitted{};
        require(winand::guest::EmitGuestInstruction(
            short_decoded, semantics, 0, 0, 0, emitted, error));
        require(emitted.replacement.size() == short_decoded.length &&
            emitted.replacement[0] == 0x0f && emitted.replacement[1] == 0x0b);

        const uint8_t near_jcc[]{0x0f, static_cast<uint8_t>(0x80 | condition),
            0, 0, 0, 0};
        const auto near_decoded = winand::guest::DecodeGuestInstruction(
            std::span<const uint8_t>(near_jcc, sizeof(near_jcc)), guest_base);
        require(near_decoded.is_conditional_branch &&
            near_decoded.has_condition_code &&
            near_decoded.condition_code == condition);
    }

    std::string error;
    constexpr std::array<uint8_t, 4> loop_opcodes{0xe0, 0xe1, 0xe2, 0xe3};
    for (const uint8_t opcode : loop_opcodes) {
        const uint8_t loop_bytes[]{opcode, 0xfe};
        const auto loop_decoded = winand::guest::DecodeGuestInstruction(
            std::span<const uint8_t>(loop_bytes, sizeof(loop_bytes)), guest_base);
        require(loop_decoded.is_conditional_branch && loop_decoded.is_loop_branch &&
            loop_decoded.opcode == opcode && loop_decoded.address_width_bits == 64);
        winand::guest::GuestInstructionSemantics loop_semantics{};
        require(winand::guest::ClassifyGuestInstruction(
            loop_decoded, loop_semantics, error));
        require(loop_semantics.kind == winand::guest::GuestInstructionKind::control_flow &&
            loop_semantics.control_flow == winand::guest::GuestControlFlowKind::loop_branch);
        winand::guest::GuestSegmentTranslation emitted{};
        require(winand::guest::EmitGuestInstruction(
            loop_decoded, loop_semantics, 0, 0, 0, emitted, error));
        require(emitted.replacement.size() == 2 &&
            emitted.replacement[0] == 0x0f && emitted.replacement[1] == 0x0b);
    }

    const uint8_t address32_jrcxz[]{0x67, 0xe3, 0x00};
    const auto jecxz_decoded = winand::guest::DecodeGuestInstruction(
        std::span<const uint8_t>(address32_jrcxz, sizeof(address32_jrcxz)), guest_base);
    require(jecxz_decoded.is_loop_branch && jecxz_decoded.opcode == 0xe3 &&
        jecxz_decoded.address_width_bits == 32);
    winand::guest::GuestInstructionSemantics jecxz_semantics{};
    require(winand::guest::ClassifyGuestInstruction(
        jecxz_decoded, jecxz_semantics, error));
    require(jecxz_semantics.control_flow ==
        winand::guest::GuestControlFlowKind::loop_branch);

    const uint8_t external_loop[]{0xe2, 0x7f};
    const auto external_decoded = winand::guest::DecodeGuestInstruction(
        std::span<const uint8_t>(external_loop, sizeof(external_loop)), guest_base);
    winand::guest::ValidateGuestControlFlowTargets(
        std::span<const winand::guest::DecodedInstruction>(&external_decoded, 1),
        guest_base, sizeof(external_loop), true);
    const auto translated_loop = winand::guest::TranslatePublishedGuestCode(
        std::span<const uint8_t>(external_loop, sizeof(external_loop)),
        nullptr, guest_base, 0x200000);
    require(translated_loop.bytes.size() == 2 &&
        translated_loop.bytes[0] == 0x0f && translated_loop.bytes[1] == 0x0b &&
        translated_loop.control_flow_sites.size() == 1 &&
        translated_loop.control_flow_sites[0].kind ==
            winand::guest::GuestControlFlowKind::loop_branch);
}

void local_short_branch_promotes_when_shadow_expansion_exceeds_rel8() {
    constexpr uint64_t guest_base = 0x100000;
    constexpr uint64_t shadow_base = 0x200000;
    std::vector<uint8_t> code{
        0x74, 0x7f,                   // jz target at source offset 129
        0x66, 0x64, 0x89, 0x21        // mov fs:[rcx], sp; expands to five bytes
    };
    code.insert(code.end(), 123, 0x90);
    const uint8_t target[]{0xb8, 42, 0, 0, 0, 0xc3};
    code.insert(code.end(), target, target + sizeof(target));

    const auto translated = winand::guest::TranslatePublishedGuestCode(
        code, {}, guest_base, shadow_base);
    require(translated.pc_map.front().guest_offset == 0 &&
        translated.pc_map.front().guest_length == 2 &&
        translated.pc_map.front().shadow_length == 6 &&
        !translated.pc_map.front().linear);
    require(translated.bytes[0] == 0x0f && translated.bytes[1] == 0x84);
    int32_t displacement = 0;
    std::memcpy(&displacement, translated.bytes.data() + 2, sizeof(displacement));

    size_t target_shadow_offset = SIZE_MAX;
    for (const auto& entry : translated.pc_map) {
        if (129 < entry.guest_offset ||
            129 - entry.guest_offset >= entry.guest_length)
            continue;
        target_shadow_offset = entry.shadow_offset +
            (entry.linear ? 129 - entry.guest_offset : 0);
        break;
    }
    require(target_shadow_offset != SIZE_MAX && target_shadow_offset > 133);
    require(displacement == static_cast<int32_t>(target_shadow_offset - 6));
    require(displacement > 127);
    require(std::none_of(translated.control_flow_sites.begin(),
        translated.control_flow_sites.end(), [](const auto& site) {
            return site.instruction_offset == 0;
        }));
}

void loop_family_dispatch_preserves_count_width_and_flags() {
    constexpr size_t page_size = 4096;
    auto* source = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(source != MAP_FAILED && source != nullptr);
    std::fill(source, source + page_size, 0x90);

    const uint8_t loop_taken[]{
        0xb9, 2, 0, 0, 0,             // mov ecx, 2
        0xe2, 0x06,                   // loop target
        0xb8, 7, 0, 0, 0, 0xc3,      // fallthrough: return 7
        0xb8, 42, 0, 0, 0, 0xc3};    // target: return 42
    std::memcpy(source, loop_taken, sizeof(loop_taken));

    const uint8_t loop_not_taken[]{
        0xb9, 1, 0, 0, 0,             // mov ecx, 1
        0xe2, 0x06,                   // loop target (decrements to zero)
        0xb8, 7, 0, 0, 0, 0xc3,
        0xb8, 42, 0, 0, 0, 0xc3};
    std::memcpy(source + 32, loop_not_taken, sizeof(loop_not_taken));

    const uint8_t loope_flags[]{
        0xb9, 2, 0, 0, 0,             // mov ecx, 2
        0x31, 0xc0,                   // xor eax, eax (ZF=1)
        0xe1, 0x06,                   // loope target
        0xb8, 7, 0, 0, 0, 0xc3,
        0x0f, 0x94, 0xc0, 0xc3};      // target: sete al; ret
    std::memcpy(source + 64, loope_flags, sizeof(loope_flags));

    const uint8_t loopne_flags[]{
        0xb9, 2, 0, 0, 0,             // mov ecx, 2
        0xb8, 1, 0, 0, 0,             // mov eax, 1
        0x85, 0xc0,                   // test eax, eax (ZF=0)
        0xe0, 0x06,                   // loopne target
        0xb8, 7, 0, 0, 0, 0xc3,
        0x0f, 0x94, 0xc0, 0xc3};      // target: sete al; ret
    std::memcpy(source + 96, loopne_flags, sizeof(loopne_flags));

    const uint8_t jrcxz[]{
        0x31, 0xc9,                   // xor ecx, ecx
        0xe3, 0x06,                   // jrcxz target
        0xb8, 7, 0, 0, 0, 0xc3,
        0x48, 0x89, 0xc8, 0xc3};      // target: mov rax, rcx; ret
    std::memcpy(source + 128, jrcxz, sizeof(jrcxz));

    const uint8_t jecxz_width[]{
        0x48, 0xb9, 0, 0, 0, 0, 1, 0, 0, 0, // mov rcx, 0x100000000
        0x67, 0xe3, 0x06,                   // jecxz target (ECX == 0)
        0xb8, 7, 0, 0, 0, 0xc3,
        0x48, 0x89, 0xc8, 0xc3};             // target: mov rax, rcx; ret
    std::memcpy(source + 160, jecxz_width, sizeof(jecxz_width));

    const uint8_t loop_width[]{
        0x48, 0xb9, 1, 0, 0, 0, 1, 0, 0, 0, // mov rcx, 0x100000001
        0x67, 0xe2, 0x06,                   // loop ecx (decrements to zero)
        0xb8, 7, 0, 0, 0, 0xc3,
        0xb8, 42, 0, 0, 0, 0xc3};           // incorrect 64-bit path would branch
    std::memcpy(source + 192, loop_width, sizeof(loop_width));

    const uint8_t loop64_width[]{
        0x48, 0xb9, 1, 0, 0, 0, 1, 0, 0, 0, // mov rcx, 0x100000001
        0xe2, 0x06,                         // loop rcx (remains nonzero)
        0xb8, 7, 0, 0, 0, 0xc3,
        0xb8, 42, 0, 0, 0, 0xc3};
    std::memcpy(source + 224, loop64_width, sizeof(loop64_width));

    const uint8_t loope_not_taken[]{
        0xb9, 2, 0, 0, 0,             // mov ecx, 2
        0xb8, 1, 0, 0, 0,             // mov eax, 1
        0x85, 0xc0,                   // test eax, eax (ZF=0)
        0xe1, 0x06,                   // loope must fall through
        0xb8, 7, 0, 0, 0, 0xc3,
        0xb8, 42, 0, 0, 0, 0xc3};
    std::memcpy(source + 256, loope_not_taken, sizeof(loope_not_taken));

    const uint8_t loopne_not_taken[]{
        0xb9, 2, 0, 0, 0,             // mov ecx, 2
        0x31, 0xc0,                   // xor eax, eax (ZF=1)
        0xe0, 0x06,                   // loopne must fall through
        0xb8, 7, 0, 0, 0, 0xc3,
        0xb8, 42, 0, 0, 0, 0xc3};
    std::memcpy(source + 288, loopne_not_taken, sizeof(loopne_not_taken));

    require(winand_register_guest_jit_code_range(source, page_size) == 0);
    require(winand_register_guest_jit_code_range(source + 64, 64) != 0);
    require(winand_is_guest_code_range(
        reinterpret_cast<uintptr_t>(source + 64), 1));
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    winand_guest_jit_set_control_flow_dispatcher(
        winand::guest::DispatchGuestControlFlow);
    require(mprotect(source, page_size, PROT_READ | PROT_EXEC) == 0);

    const auto invoke = [&](size_t offset) {
        auto* const entry = winand_guest_jit_call_begin(source + offset);
        require(entry != nullptr);
        const auto result = reinterpret_cast<uint64_t (BIONIC_CALL *)()>(entry)();
        winand_guest_jit_call_end();
        return result;
    };
    require(invoke(0) == 42);
    require(invoke(32) == 7);
    require(invoke(64) == 1);   // LOOP(E) must preserve ZF for target code.
    require(invoke(96) == 0);   // LOOPNE must branch with ZF clear.
    require(invoke(128) == 0);  // JRCXZ tests RCX without decrementing it.
    require(invoke(160) == 0x100000000ull); // JECXZ tests ECX, not RCX.
    require(invoke(192) == 7);  // 32-bit LOOP decrements ECX and zero-extends RCX.
    require(invoke(224) == 42); // 64-bit LOOP decrements full RCX.
    require(invoke(256) == 7);  // LOOPE falls through when ZF is clear.
    require(invoke(288) == 7);  // LOOPNE falls through when ZF is set.

    require(winand_guest_jit_invalidate(source, page_size) != 0);
    winand_unregister_guest_jit_code_range(source, page_size);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(source, page_size) == 0);
}

void conditional_branches_dispatch_across_generations_and_fallthrough() {
    constexpr size_t page_size = 4096;
    constexpr int map_32bit = 0x40;
    auto* source = static_cast<uint8_t*>(mmap(nullptr, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | map_32bit, -1, 0));
    require(source != MAP_FAILED && source != nullptr);
    const auto source_address = reinterpret_cast<uintptr_t>(source);
    const auto target_hint_address =
        static_cast<uint64_t>(source_address) + 0x10000 + page_size <= 0x100000000ull
            ? source_address + 0x10000 : source_address - 0x10000;
    auto* target_hint = reinterpret_cast<void*>(target_hint_address);
    auto* target = static_cast<uint8_t*>(mmap(target_hint, page_size,
        PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | map_32bit, -1, 0));
    require(target != MAP_FAILED && target != nullptr);
    const auto target_delta = static_cast<int64_t>(reinterpret_cast<uintptr_t>(target)) -
        static_cast<int64_t>(reinterpret_cast<uintptr_t>(source) + 8);
    require(target_delta >= INT32_MIN && target_delta <= INT32_MAX);

    // Function at source+0: XOR sets ZF, so JZ transfers to another mapping
    // generation. Function at source+32: TEST clears ZF, so JZ resumes at its
    // same-generation fallthrough instruction.
    std::fill_n(source, page_size, 0x90);
    uint8_t taken[]{
        0x31, 0xc0,                         // xor eax, eax
        0x0f, 0x84, 0, 0, 0, 0,           // jz target
        0xb8, 1, 0, 0, 0, 0xc3            // fallthrough: return 1
    };
    const int32_t taken_displacement = static_cast<int32_t>(target_delta);
    std::memcpy(taken + 4, &taken_displacement, sizeof(taken_displacement));
    std::memcpy(source, taken, sizeof(taken));

    uint8_t not_taken[]{
        0xb8, 1, 0, 0, 0,                 // mov eax, 1
        0x85, 0xc0,                       // test eax, eax
        0x0f, 0x84, 0, 0, 0, 0,          // jz target (not taken)
        0xb8, 7, 0, 0, 0, 0xc3           // fallthrough: return 7
    };
    const auto not_taken_delta = target_delta - 37;
    require(not_taken_delta >= INT32_MIN && not_taken_delta <= INT32_MAX);
    const int32_t not_taken_displacement = static_cast<int32_t>(not_taken_delta);
    std::memcpy(not_taken + 9, &not_taken_displacement,
        sizeof(not_taken_displacement));
    std::memcpy(source + 32, not_taken, sizeof(not_taken));

    uint8_t direct_jump[]{0xe9, 0, 0, 0, 0};
    const auto jump_delta = target_delta - 61;
    require(jump_delta >= INT32_MIN && jump_delta <= INT32_MAX);
    const int32_t jump_displacement = static_cast<int32_t>(jump_delta);
    std::memcpy(direct_jump + 1, &jump_displacement, sizeof(jump_displacement));
    std::memcpy(source + 64, direct_jump, sizeof(direct_jump));

    const uint8_t target_code[]{0xb8, 42, 0, 0, 0, 0xc3};
    std::memcpy(target, target_code, sizeof(target_code));
    require(winand_register_guest_jit_code_range(source, page_size) == 0);
    require(winand_register_guest_jit_code_range(target, page_size) == 0);
    winand_guest_jit_set_translator(
        winand::guest::TranslatePublishedGuestCodeToShadow);
    winand_guest_jit_set_control_flow_dispatcher(
        winand::guest::DispatchGuestControlFlow);
    require(mprotect(source, page_size, PROT_READ | PROT_EXEC) == 0);
    require(mprotect(target, page_size, PROT_READ | PROT_EXEC) == 0);

    auto* const taken_entry = winand_guest_jit_call_begin(source);
    require(taken_entry != nullptr);
    const int taken_result = reinterpret_cast<int (BIONIC_CALL *)()>(taken_entry)();
    winand_guest_jit_call_end();
    require(taken_result == 42);

    auto* const fallthrough_entry = winand_guest_jit_call_begin(source + 32);
    require(fallthrough_entry != nullptr);
    const int fallthrough_result =
        reinterpret_cast<int (BIONIC_CALL *)()>(fallthrough_entry)();
    winand_guest_jit_call_end();
    require(fallthrough_result == 7);

    auto* const jump_entry = winand_guest_jit_call_begin(source + 64);
    require(jump_entry != nullptr);
    const int jump_result = reinterpret_cast<int (BIONIC_CALL *)()>(jump_entry)();
    winand_guest_jit_call_end();
    require(jump_result == 42);

    require(winand_guest_jit_invalidate(source, page_size) != 0);
    require(winand_guest_jit_invalidate(target, page_size) != 0);
    winand_unregister_guest_jit_code_range(source, page_size);
    winand_unregister_guest_jit_code_range(target, page_size);
    winand_guest_jit_set_translator(nullptr);
    require(munmap(source, page_size) == 0);
    require(munmap(target, page_size) == 0);
}

void static_elf_segment_thunk_uses_guest_thread_state() {
    constexpr size_t page_size = 4096;
    constexpr size_t code_size = 6;
    constexpr uintptr_t expected_fs = 0x123456789abcdef0ull;
    auto* guest = static_cast<uint8_t*>(::VirtualAlloc(nullptr, page_size,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);

    // RDFSBASE RAX; RET. Static ELF function preparation must publish the
    // same guest-state thunk used by the dynamic translator.
    const uint8_t code[]{0xf3, 0x48, 0x0f, 0xae, 0xc0, 0xc3};
    std::memcpy(guest, code, sizeof(code));
    DWORD previous = 0;
    require(::VirtualProtect(guest, page_size, PAGE_EXECUTE_READ, &previous) != FALSE);

    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + page_size, 0};
    require(winand_register_image(guest, "wuge-static-segment-test", &segment, 1) == 0);
    require(winand_register_guest_image_code_range(guest, guest, code_size) == 0);

    auto* const thread = winand_guest_thread_state_current();
    require(thread != nullptr);
    const auto previous_fs = thread->guest_fs_base;
    thread->guest_fs_base = expected_fs;
    require(winand::guest::PrepareStaticGuestFunction(guest, code_size) == 0);
    auto* const entry = winand_guest_jit_call_begin(guest);
    require(entry != nullptr);
    const auto result = reinterpret_cast<uintptr_t (BIONIC_CALL *)()>(entry)();
    winand_guest_jit_call_end();
    require(result == expected_fs);
    thread->guest_fs_base = previous_fs;

    winand_unregister_image(guest);
    require(::VirtualFree(guest, 0, MEM_RELEASE) != FALSE);
}

void static_guest_shadow_uses_reserved_bundle_arena() {
	constexpr size_t arena_size = 64 * 1024 * 1024;
	constexpr size_t image_offset = 32 * 1024 * 1024;
	constexpr size_t page_size = 4096;
	constexpr size_t code_size = 6;
	constexpr uintptr_t expected_fs = 0x123456789abcdef0ull;
	auto* arena = static_cast<uint8_t*>(::VirtualAlloc(nullptr, arena_size,
		MEM_RESERVE, PAGE_NOACCESS));
	require(arena != nullptr);
	auto* guest = static_cast<uint8_t*>(::VirtualAlloc(arena + image_offset,
		page_size, MEM_COMMIT, PAGE_READWRITE));
	require(guest == arena + image_offset);
	// RDFSBASE RAX; RET forces static preparation to publish a segment thunk
	// beside the shadow, inside the bundle's pre-reserved address arena.
	const uint8_t code[]{0xf3, 0x48, 0x0f, 0xae, 0xc0, 0xc3};
	std::memcpy(guest, code, sizeof(code));
	DWORD previous = 0;
	require(::VirtualProtect(guest, page_size, PAGE_EXECUTE_READ, &previous) != FALSE);

	const winand_image_segment segment{
		reinterpret_cast<uintptr_t>(guest),
		reinterpret_cast<uintptr_t>(guest) + page_size, 0};
	require(winand_register_image(arena, "wuge-reserved-arena-shadow-test",
		&segment, 1) == 0);
	require(winand_register_guest_image_code_range(arena, guest, code_size) == 0);
	auto* const thread = winand_guest_thread_state_current();
	require(thread != nullptr);
	const auto previous_fs = thread->guest_fs_base;
	thread->guest_fs_base = expected_fs;
	require(winand::guest::PrepareStaticGuestFunction(guest, code_size) == 0);

	auto* const entry = winand_guest_jit_call_begin(guest);
	require(entry != nullptr);
	MEMORY_BASIC_INFORMATION shadow_region{};
	require(::VirtualQuery(entry, &shadow_region, sizeof(shadow_region)) ==
		sizeof(shadow_region));
	require(shadow_region.AllocationBase == arena);
	require(shadow_region.State == MEM_COMMIT);
	require(reinterpret_cast<uintptr_t>(entry) != reinterpret_cast<uintptr_t>(guest));
	int32_t thunk_displacement = 0;
	std::memcpy(&thunk_displacement, static_cast<uint8_t*>(entry) + 1,
		sizeof(thunk_displacement));
	auto* const thunk = static_cast<uint8_t*>(entry) + 5 + thunk_displacement;
	MEMORY_BASIC_INFORMATION thunk_region{};
	require(::VirtualQuery(thunk, &thunk_region, sizeof(thunk_region)) ==
		sizeof(thunk_region));
	require(thunk_region.AllocationBase == arena);
	require(thunk_region.State == MEM_COMMIT);
	require(winand_is_guest_shadow_thunk_for_owner(
		reinterpret_cast<uintptr_t>(thunk), entry));
	uintptr_t mapped_guest_pc = 0;
	uintptr_t thunk_offset = 0;
	require(winand_guest_pc_for_shadow(reinterpret_cast<uintptr_t>(thunk),
		&mapped_guest_pc, &thunk_offset));
	require(mapped_guest_pc == reinterpret_cast<uintptr_t>(guest));
	const auto result = reinterpret_cast<uintptr_t (BIONIC_CALL *)()>(entry)();
	winand_guest_jit_call_end();
	require(result == expected_fs);
	thread->guest_fs_base = previous_fs;

	void* const shadow_entry = entry;
	winand_unregister_image(arena);
	MEMORY_BASIC_INFORMATION retired_shadow_region{};
	require(::VirtualQuery(shadow_entry, &retired_shadow_region,
		sizeof(retired_shadow_region)) == sizeof(retired_shadow_region));
	require(retired_shadow_region.State == MEM_RESERVE);
	require(retired_shadow_region.AllocationBase == arena);
	require(::VirtualFree(arena, 0, MEM_RELEASE) != FALSE);
}

void static_image_code_ranges_scale_without_linear_registration_scans() {
    constexpr size_t image_size = 1024 * 1024;
    constexpr size_t range_count = 4096;
    constexpr size_t range_stride = 16;
    constexpr size_t range_size = 8;
    auto* guest = static_cast<uint8_t*>(::VirtualAlloc(nullptr, image_size,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);
    std::memset(guest, 0x90, image_size);
    DWORD previous = 0;
    require(::VirtualProtect(guest, image_size, PAGE_EXECUTE_READ, &previous) != FALSE);
    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + image_size, 0};
    require(winand_register_image(guest, "wuge-static-range-index-test", &segment, 1) == 0);
    for (size_t index = 0; index < range_count; ++index) {
        require(winand_register_guest_image_code_range(guest,
            guest + index * range_stride, range_size) == 0);
    }
    require(winand_register_guest_image_code_range(guest, guest, range_size) == 0);
    require(winand_register_guest_image_code_range(guest, guest + 4, range_size) == -1);
    winand_unregister_image(guest);
    require(::VirtualFree(guest, 0, MEM_RELEASE) != FALSE);
}

void static_guest_callback_uses_scoped_generation_dispatch() {
    constexpr size_t code_size = 29;
    auto* guest = static_cast<uint8_t*>(::VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);
    std::array<uint8_t, code_size> code{
        0x48, 0xb8,             // movabs rax, guest_entry + 12
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xe0,             // jmp rax
        0xe8, 0x03, 0, 0, 0,    // call guest_entry + 20
        0x89, 0x07,             // mov dword ptr [rdi], eax
        0xc3,                   // ret
        0xb8, 42, 0, 0, 0,      // callee: mov eax, 42
        0xc3,                   // ret
        0x0f, 0x0b,             // faulting guest entry: UD2
        0xc3};                  // unreachable ret
    const uint64_t target = reinterpret_cast<uintptr_t>(guest) + 12;
    std::memcpy(code.data() + 2, &target, sizeof(target));
    std::memcpy(guest, code.data(), code.size());
    std::array<uint8_t, code_size> authoritative_source{};
    std::copy_n(guest, code_size, authoritative_source.begin());
    auto* const incomplete = guest + 64;
    incomplete[0] = 0xc3; // ret
    incomplete[1] = 0x00; // truncated ADD, not an instruction boundary
    DWORD previous = 0;
    require(::VirtualProtect(guest, 4096, PAGE_EXECUTE_READ, &previous) != FALSE);

    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + 4096, 0};
    require(winand_register_image(guest, "wuge-callback-test", &segment, 1) == 0);
    require(winand_register_guest_image_code_range(guest, guest, code_size) == 0);
    require(winand_register_guest_image_code_range(guest, incomplete, 2) == 0);
    require(winand::guest::PrepareStaticGuestFunction(incomplete, 2) == -1);

    int result = 0;
    require(winand::guest::PrepareStaticGuestFunction(guest, code_size) == 0);
    require(std::memcmp(guest, authoritative_source.data(), code_size) == 0);
    require(winand::guest::PrepareStaticGuestFunction(guest, code_size) == 0);
    winand_guest_code_identity identity{};
    winand_guest_code_lease lease{};
    require(winand_guest_jit_acquire_guest_entry(guest, &identity, &lease) == 0);
    require(identity.object_id != 0 && identity.object_generation != 0);
    require(winand_guest_jit_lease_entry(&lease, guest) != guest);
    winand_guest_jit_release(&lease);
    require(winand::guest::DispatchStaticGuestCallback(guest, code_size, &result) == 0);
    require(result == 42);
    require(std::memcmp(guest, authoritative_source.data(), code_size) == 0);

    using GuestCallback = void (BIONIC_CALL *)(void*);
    result = 0;
    winand::guest::InvokeGuestCodeEntry(
        reinterpret_cast<GuestCallback>(guest), &result);
    require(result == 42);

    // JNI/JavaVM function-table calls use the same generation-aware entry
    // path as direct ART callbacks, rather than invoking a raw guest pointer.
    std::array<void*, 1> function_table{reinterpret_cast<void*>(guest)};
    const auto jni_callback =
        winand::guest::MakeGuestJniFunction<GuestCallback>(function_table.data(), 0);
    require(static_cast<bool>(jni_callback));
    result = 0;
    jni_callback(&result);
    require(result == 42);

    function_table[0] = nullptr;
    const auto missing_jni_callback =
        winand::guest::MakeGuestJniFunction<GuestCallback>(function_table.data(), 0);
    require(!missing_jni_callback);
    bool missing_entry_rejected = false;
    try {
        missing_jni_callback(&result);
    } catch (const std::runtime_error&) {
        missing_entry_rejected = true;
    }
    require(missing_entry_rejected);

    // A guest SEH fault must release only leases created by the failing JNI
    // entry. The already-active caller generation remains entered and leased.
    auto* const root_shadow = winand_guest_jit_call_begin(guest);
    require(root_shadow != nullptr);
    const auto caller_depth = winand_guest_jit_call_depth();
    require(caller_depth == 1);
    using FaultingGuestCallback = void (BIONIC_CALL *)();
    bool guest_fault_reported = false;
    try {
        winand::guest::InvokeGuestCodeEntry(
            reinterpret_cast<FaultingGuestCallback>(guest + 26));
    } catch (const std::runtime_error&) {
        guest_fault_reported = true;
    }
    require(guest_fault_reported);
    require(winand_guest_jit_call_depth() == caller_depth);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_depth() == 0);

    winand_unregister_image(guest);
    require(::VirtualFree(guest, 0, MEM_RELEASE) != FALSE);
}

void cfi_slowpath_dispatches_from_non_executable_source() {
    constexpr size_t page = 4096;
    auto* const guest = static_cast<uint8_t*>(::VirtualAlloc(nullptr, page * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);
    constexpr uint8_t code[]{0x89, 0x3e, 0xc3}; // mov [rsi], edi; ret
    std::memcpy(guest, code, sizeof(code));
    DWORD previous = 0;
    require(::VirtualProtect(guest, page, PAGE_READONLY, &previous) != FALSE);

    const auto base = reinterpret_cast<uintptr_t>(guest);
    const winand_image_segment segment{base, base + page * 2, 0};
    require(winand_register_image(guest, "wuge-cfi-test", &segment, 1) == 0);
    const Elf64_Phdr headers[]{
        {1, 5, 0, 0, 0, page, page, page},
        {1, 6, page, page, page, page, page, page},
    };
    require(winand_register_phdrs(guest, "wuge-cfi-test", headers, 2, 0, guest) == 0);
    require(winand_register_guest_image_function(guest, guest, sizeof(code),
        winand::guest::PrepareStaticGuestFunction,
        winand::guest::DispatchStaticGuestCallback) == 0);

    using SlowPath = void (BIONIC_CALL *)(uint64_t, void*, void*);
    const auto slowpath = reinterpret_cast<SlowPath>(::GetProcAddress(
        ::GetModuleHandleW(L"libbionic-win.dll"), "__cfi_slowpath_diag"));
    require(slowpath != nullptr);
    const auto depth = winand_guest_jit_call_depth();
    auto* const result = reinterpret_cast<int*>(guest + page);
    slowpath(42, result, nullptr);
    require(*result == 42);
    require(winand_guest_jit_call_depth() == depth);

    winand_unregister_phdrs(guest);
    winand_unregister_image(guest);
}

void imported_native_functions_dispatch_without_guest_image_lookup(bool lookup_only = false) {
    auto* guest = static_cast<uint8_t*>(::VirtualAlloc(nullptr, 4096,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    require(guest != nullptr);

    // First entry calls the resolved import directly through a GOT-like
    // absolute function pointer. Second entry calls a guest PLT stub whose
    // indirect JMP resolves to that same native import.
    constexpr size_t direct_offset = 0;
    constexpr size_t direct_size = 24;
    constexpr size_t plt_offset = 64;
    constexpr size_t plt_size = 23;
    constexpr size_t got_offset = 128;
    std::array<uint8_t, direct_size> direct_code{
        0x41, 0x54,                         // push r12
        0x49, 0x89, 0xfc,                   // mov r12, rdi
        0x48, 0xb8,                         // movabs rax, host import
        0, 0, 0, 0, 0, 0, 0, 0,
        0xff, 0xd0,                         // call rax
        0x41, 0x89, 0x04, 0x24,             // mov [r12], eax
        0x41, 0x5c,                         // pop r12
        0xc3};                              // ret
    const auto native_target = reinterpret_cast<uintptr_t>(
        &native_import_for_wuge_test);
    std::memcpy(direct_code.data() + 7, &native_target, sizeof(native_target));
    std::copy(direct_code.begin(), direct_code.end(), guest + direct_offset);

    std::array<uint8_t, plt_size> plt_code{
        0x41, 0x54,                         // push r12
        0x49, 0x89, 0xfc,                   // mov r12, rdi
        0xe8, 0x07, 0, 0, 0,               // call local PLT stub at +17
        0x41, 0x89, 0x04, 0x24,             // mov [r12], eax
        0x41, 0x5c,                         // pop r12
        0xc3,                               // ret
        0xff, 0x25, 0x29, 0, 0, 0};        // jmp qword ptr [rip + GOT]
    std::copy(plt_code.begin(), plt_code.end(), guest + plt_offset);
    std::memcpy(guest + got_offset, &native_target, sizeof(native_target));

    DWORD previous = 0;
    require(::VirtualProtect(guest, 4096, PAGE_EXECUTE_READ, &previous) != FALSE);
    const winand_image_segment segment{
        reinterpret_cast<uintptr_t>(guest),
        reinterpret_cast<uintptr_t>(guest) + 4096, 0};
    require(winand_register_image(guest, "wuge-host-import-dispatch-test",
        &segment, 1) == 0);
    const Elf64_Phdr header{
        1, 5, 0, 0, 0, 4096, 4096, 4096};
    require(winand_register_phdrs(guest, "wuge-host-import-dispatch-test",
        &header, 1, 0, nullptr) == 0);
    require(winand_register_guest_image_function(guest,
        guest + direct_offset, direct_size,
        winand::guest::PrepareStaticGuestFunction,
        winand::guest::DispatchStaticGuestCallback) == 0);
    require(winand_register_guest_image_function(guest,
        guest + plt_offset, plt_size,
        winand::guest::PrepareStaticGuestFunction,
        winand::guest::DispatchStaticGuestCallback) == 0);
    require(winand_register_guest_host_function(guest,
        reinterpret_cast<const void*>(native_target)) == 1);
    require(winand_is_guest_host_function(native_target));

    // Resolve interior PCs through the global ordered function index. The
    // preparer must still receive the owning function's true entry and extent.
    require(winand_prepare_guest_image_code(guest + direct_offset + 1) == 0);
    require(winand_prepare_guest_image_code(guest + plt_offset + 1) == 0);
    if (lookup_only) {
        winand_guest_code_identity identity{};
        winand_guest_code_lease lease{};
        require(winand_guest_jit_acquire_guest_entry(
            guest + plt_offset, &identity, &lease) == 0);
        require(winand_guest_jit_lease_entry(&lease, guest + plt_offset) != nullptr);
        const WinAndDlBackend backend{nullptr, nullptr,
            [](void*, void*, const char* symbol) noexcept -> void* {
                return reinterpret_cast<void*>(::GetProcAddress(
                    ::GetModuleHandleW(L"libbionic-win.dll"), symbol));
            }, nullptr, nullptr};
        const auto* previous_backend = winand_set_dl_backend(&backend);
        auto* const dynamic_target = dlsym(RTLD_DEFAULT, "sigaction64");
        winand_set_dl_backend(previous_backend);
        require(dynamic_target != nullptr);
        require(winand_is_guest_host_function(reinterpret_cast<uintptr_t>(dynamic_target)));
        require(winand_guest_jit_call_begin(dynamic_target) == dynamic_target);
        winand_guest_jit_call_end();
        winand_guest_jit_release(&lease);
        winand_unregister_phdrs(guest);
        require(!winand_is_guest_host_function(reinterpret_cast<uintptr_t>(dynamic_target)));
        return;
    }
    int result = 0;
    require(winand::guest::DispatchStaticGuestCallback(
        guest + direct_offset, direct_size, &result) == 0);
    require(result == 42);
    result = 0;
    require(winand::guest::DispatchStaticGuestCallback(
        guest + plt_offset, plt_size, &result) == 0);
    require(result == 42);

    // Framework initializers and other root-entry paths can own an entered
    // shadow lease without a GuestCallExecution frame. A PLT CALL within that
    // same shadow already has a valid native return PC on the guest stack;
    // the host-import tail transfer must preserve it rather than requiring a
    // nested guest-call frame.
    winand_guest_code_identity root_identity{};
    winand_guest_code_lease root_lease{};
    require(winand_guest_jit_acquire_guest_entry(
        guest + plt_offset, &root_identity, &root_lease) == 0);
    auto* const root_shadow = winand_guest_jit_lease_entry(
        &root_lease, guest + plt_offset);
    require(root_shadow != nullptr);
    uintptr_t root_return = reinterpret_cast<uintptr_t>(root_shadow);
    require(winand_guest_jit_guest_host_tail_transfer(&root_return) == root_shadow);
    winand_guest_jit_release(&root_lease);

    // A root initializer can also tail-jump directly to a native import. Its
    // return address belongs to the host adapter, not a guest caller shadow.
    auto* const root_call_entry = winand_guest_jit_call_begin(guest + plt_offset);
    require(root_call_entry != nullptr);
    uintptr_t host_return = reinterpret_cast<uintptr_t>(
        &native_import_for_wuge_test);
    require(winand_guest_jit_guest_host_tail_transfer(&host_return) ==
        reinterpret_cast<void*>(host_return));
    winand_guest_jit_call_end();

    // Host-side callback adapters may receive a function pointer that was
    // resolved from this image's native import table. It is not guest code:
    // call_begin must return the exact native address without trying to find
    // an ELF shadow, while still participating in scoped call-depth cleanup.
    const auto initial_call_depth = winand_guest_jit_call_depth();
    auto* native_entry = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(native_target));
    require(native_entry == reinterpret_cast<void*>(native_target));
    require(winand_guest_jit_call_depth() == initial_call_depth + 1);
    using NativeImport = int (BIONIC_CALL*)() noexcept;
    require(reinterpret_cast<NativeImport>(native_entry)() == 42);

    auto* nested_native_entry = winand_guest_jit_call_begin(
        reinterpret_cast<const void*>(native_target));
    require(nested_native_entry == reinterpret_cast<void*>(native_target));
    require(winand_guest_jit_call_depth() == initial_call_depth + 2);
    require(reinterpret_cast<NativeImport>(nested_native_entry)() == 42);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_depth() == initial_call_depth + 1);
    winand_guest_jit_call_end();
    require(winand_guest_jit_call_depth() == initial_call_depth);

    int callback_result = 0;
    require(winand_invoke_guest_callback(
        &native_import_for_wuge_test, callback_result));
    require(callback_result == 42);
    require(winand_guest_jit_call_depth() == initial_call_depth);

    winand_unregister_phdrs(guest);
    require(!winand_is_guest_host_function(native_target));
    require(winand_prepare_guest_image_code(guest + direct_offset) != 0);
}

} // namespace

int main(int argc, char** argv) {
    try {
        require(::SetEnvironmentVariableW(
            L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", L"1") != FALSE);
        winand_guest_jit_set_control_flow_dispatcher(
            winand::guest::DispatchGuestControlFlow);
        if (argc == 2 && std::strcmp(argv[1], "--native-import-dispatch") == 0) {
            cfi_slowpath_dispatches_from_non_executable_source();
            imported_native_functions_dispatch_without_guest_image_lookup(true);
            return 0;
        }
        publication_cache_tracks_translated_instruction_prefix();
        standalone_translation_does_not_publish_thunk_metadata();
        translates_call_and_return_to_generation_dispatch_sites();
        translates_indirect_jump_to_generation_dispatch_site();
        guest_segment_base_operations_use_guest_thread_state();
        routes_absolute_fs_moves_through_guest_state();
        relocates_pc_relative_data_references_for_shadow_code();
        routes_absolute_fs_byte_load_and_compare();
        rejects_unsupported_guest_operations_before_publishing_bytes();
        lowers_supported_guest_gs_operations_to_shadow_thunks();
        translates_guest_rsp_as_a_gs_store_source();
        executes_dynamic_guest_gs_shadow_thunks();
        executes_guest_segment_byte_and_sign_extending_moves();
        dynamic_syscalls_are_rewritten_and_reported_to_the_publication_layer();
        short_fs_instruction_expands_and_maps_following_guest_pc();
        published_expanded_code_maps_syscall_and_executes_from_lease();
        dynamic_absolute_fs_reads_guest_owned_state();
        executes_indexed_movzx_word_stores_rsp_stores_and_cmpxchg();
        publication_translates_shared_alias_before_exposure();
        file_writes_invalidate_published_code_before_mutation();
        published_dynamic_syscall_uses_the_guest_syscall_gateway();
        invoke_published_guest_code_holds_lease_until_return();
        indirect_call_operand_resolves_and_leases_current_generation();
        indirect_call_scope_keeps_target_leased_until_return();
        active_generation_call_completes_during_invalidation();
        published_gs_call_dispatches_across_generations_and_returns();
        published_indirect_jump_stays_in_its_leased_generation();
        published_rip_relative_indirect_jump_resolves_guest_got_slot();
        published_indirect_jump_transfers_lease_across_generations();
        static_guest_callback_uses_scoped_generation_dispatch();
		imported_native_functions_dispatch_without_guest_image_lookup();
        static_elf_segment_thunk_uses_guest_thread_state();
		static_guest_shadow_uses_reserved_bundle_arena();
        static_image_code_ranges_scale_without_linear_registration_scans();
        decodes_jcc_and_dispatches_loop_family();
        local_short_branch_promotes_when_shadow_expansion_exceeds_rel8();
        loop_family_dispatch_preserves_count_width_and_flags();
        conditional_branches_dispatch_across_generations_and_fallthrough();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "guest code translator test failed: %s\n", error.what());
        ::ExitProcess(4);
    }
    return 0;
}
