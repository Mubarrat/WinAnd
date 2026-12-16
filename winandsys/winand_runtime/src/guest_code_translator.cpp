#include "winand/guest_code_translator.h"

#include "winand/guest_instruction_decoder.h"
#include "libc/sys/mman.h"
#include "libc/tls.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace winand::guest {
namespace {

uint32_t ResolveBionicFsSlot(uint32_t guest_offset) {
    return winand_guest_fs_slot_teb_displacement(guest_offset);
}

void ReportTranslationFailure(const char* reason) noexcept {
    static std::atomic<unsigned> reports{0};
    if (reports.fetch_add(1, std::memory_order_relaxed) >= 8) return;
    std::fprintf(stderr, "[WinAnd WUGE] Dynamic code translation failed: %s\n",
                 reason ? reason : "unknown error");
}

} // namespace

DynamicTranslation TranslatePublishedGuestCode(std::span<const uint8_t> code,
                                                GuestFsSlotResolver resolve_slot) {
    if (code.empty()) throw std::runtime_error("cannot translate an empty code range");

    const auto decoded = DecodeGuestCode(code, 0);
    DynamicTranslation result;
    result.bytes.assign(code.begin(), code.end());

    for (const auto& instruction : decoded) {
        if (instruction.is_segment_base_instruction)
            throw std::runtime_error(
                "dynamic guest segment-base instruction is unsupported");
        const size_t offset = static_cast<size_t>(instruction.guest_address);
        if (instruction.is_syscall) {
            if (instruction.length != 2 || instruction.bytes[0] != 0x0f ||
                instruction.bytes[1] != 0x05)
                throw std::runtime_error("prefixed dynamic guest SYSCALL is unsupported");
            result.bytes[offset + 1] = 0x0b;
            result.syscall_sites.push_back(offset);
            continue;
        }
        if (instruction.segment_accesses.empty()) continue;
        if (instruction.segment_accesses.size() != 1)
            throw std::runtime_error("unsupported dynamic guest FS/GS access");
        const auto& access = instruction.segment_accesses.front();
        if (access.segment != SegmentRegister::fs || !access.reads || access.writes ||
            !access.absolute_address || access.displacement_size != sizeof(uint32_t) ||
            access.segment_prefix_offset >= instruction.length ||
            access.displacement_offset > instruction.length ||
            instruction.length - access.displacement_offset < sizeof(uint32_t) ||
            access.displacement < 0 || access.size_bits == 0 || access.size_bits > 64) {
            std::ostringstream detail;
            detail << "unsupported dynamic guest segment operation at +0x" << std::hex
                   << instruction.guest_address << " (segment="
                   << (access.segment == SegmentRegister::fs ? "FS" : "GS")
                   << ", read=" << access.reads << ", write=" << access.writes
                   << ", absolute=" << access.absolute_address << ", disp=0x"
                   << access.displacement << ", disp_size="
                   << std::dec << static_cast<unsigned>(access.displacement_size)
                   << ", size=" << access.size_bits << ", bytes=";
            for (uint8_t index = 0; index < instruction.length; ++index) {
                if (index) detail << ' ';
                detail.width(2);
                detail.fill('0');
                detail << std::hex << static_cast<unsigned>(instruction.bytes[index]);
            }
            detail << ')';
            throw std::runtime_error(detail.str());
        }

        const uint64_t guest_offset = static_cast<uint64_t>(access.displacement);
        const uint64_t slot_offset = guest_offset & ~uint64_t{7};
        const uint64_t within_slot = guest_offset - slot_offset;
        const uint64_t access_bytes = (access.size_bits + 7) / 8;
        if (slot_offset > 88 || access_bytes > sizeof(uintptr_t) - within_slot)
            throw std::runtime_error("unsupported dynamic guest FS slot range");
        if (!resolve_slot)
            throw std::runtime_error("guest FS slot resolver is unavailable");
        const uint32_t teb_slot_displacement = resolve_slot(static_cast<uint32_t>(slot_offset));
        if (!teb_slot_displacement ||
            teb_slot_displacement > std::numeric_limits<uint32_t>::max() - within_slot)
            throw std::runtime_error("Windows TEB TLS slot is unavailable");
        result.bytes[offset + access.segment_prefix_offset] = 0x65;
        const auto teb_tls_displacement = static_cast<uint32_t>(
            teb_slot_displacement + within_slot);
        for (unsigned index = 0; index < 4; ++index)
            result.bytes[offset + access.displacement_offset + index] =
                static_cast<uint8_t>(teb_tls_displacement >> (index * 8));
        ++result.translated_thread_accesses;
    }
    return result;
}

int TranslatePublishedGuestCodeInPlace(void* executable_code, void* writable_alias,
                                       size_t length) noexcept {
    if (!executable_code || !writable_alias || !length || length > 16 * 1024 * 1024)
        return -1;
    const auto* source = static_cast<const uint8_t*>(executable_code);
    auto* destination = static_cast<uint8_t*>(writable_alias);
    try {
        const std::vector<uint8_t> snapshot(source, source + length);
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        const auto translated = TranslatePublishedGuestCode(
            std::span<const uint8_t>(snapshot.data(), snapshot.size()),
            ResolveBionicFsSlot);
        for (const auto site : translated.syscall_sites) {
            if (winand_guest_jit_record_syscall_site(site) != 0) return -1;
        }
        // The producer must hold its code publication lock while this callback
        // runs. Recheck the views after decode before the single commit copy.
        if (std::memcmp(source, snapshot.data(), length) != 0 ||
            std::memcmp(destination, snapshot.data(), length) != 0)
            return -1;
        if (!std::equal(translated.bytes.begin(), translated.bytes.end(), snapshot.begin()))
            std::memcpy(destination, translated.bytes.data(), length);
        if (::GetEnvironmentVariableA("WINAND_WUGE_TRACE_PUBLICATION", nullptr, 0) != 0) {
            static std::atomic<uint64_t> reports{0};
            const auto sequence = reports.fetch_add(1, std::memory_order_relaxed);
            if (sequence < 64) {
                std::fprintf(stderr,
                    "[WinAnd WUGE translation] seq=%llu code=%p bytes=%zu "
                    "thread_accesses=%zu syscall_sites=%zu result=success\n",
                    static_cast<unsigned long long>(sequence), executable_code,
                    length, translated.translated_thread_accesses,
                    translated.syscall_sites.size());
            }
        }
        return 0;
    } catch (const std::exception& failure) {
        ReportTranslationFailure(failure.what());
        return -1;
    } catch (...) {
        ReportTranslationFailure("unknown exception");
        return -1;
    }
}

} // namespace winand::guest
