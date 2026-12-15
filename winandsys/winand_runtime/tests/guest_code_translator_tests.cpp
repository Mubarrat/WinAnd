#include "winand/guest_code_translator.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <array>
#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition) {
    if (!condition) std::abort();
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
    require(translated.translated_thread_loads == 1);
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
    require(extended.translated_thread_loads == 1 && extended.bytes[0] == 0x65 &&
            extended.bytes[1] == 0x4c);

    constexpr std::array<uint8_t, 19> two_tls_slots{
        0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x64, 0x4c, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0xc3};
    const auto translated_slots = winand::guest::TranslatePublishedGuestCode(
        two_tls_slots, test_teb_tls_displacement);
    require(translated_slots.translated_thread_loads == 2);
    require(translated_slots.bytes.size() == two_tls_slots.size());
    require(translated_slots.bytes[0] == 0x65 && translated_slots.bytes[5] == 0x00 &&
            translated_slots.bytes[6] == 0x15);
    require(translated_slots.bytes[9] == 0x65 && translated_slots.bytes[14] == 0x58 &&
            translated_slots.bytes[15] == 0x15 && translated_slots.bytes[18] == 0xc3);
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

    constexpr std::array<uint8_t, 2> syscall_code{0x0f, 0x05};
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(
            syscall_code, test_teb_tls_displacement);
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
    require_rejected([&] {
        (void)winand::guest::TranslatePublishedGuestCode(simple, nullptr);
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
    require(writable != MAP_FAILED && executable != MAP_FAILED);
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

    require(munmap(writable, mapping_size) == 0);
    require(munmap(executable, mapping_size) == 0);
    require(close(fd) == 0);
    winand_set_guest_gs_base(previous_gs);
}

} // namespace

int main() {
    translates_exact_art_thread_load_without_shifting_code();
    rejects_unsupported_guest_operations_before_publishing_bytes();
    translated_instruction_reads_current_windows_thread_slot();
    publication_translates_shared_alias_before_exposure();
    return 0;
}
