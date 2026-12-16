#include "winand/art_jit_publication_adapter.h"

#include "libc/sys/mman.h"

#include <Windows.h>
#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace winand::runtime {
namespace {

using CommitCodeFunction = const std::uint8_t* (__attribute__((sysv_abi)) *)(
    void*, const std::uint8_t*, std::size_t,
    const std::uint8_t*, std::size_t, const std::uint8_t*);

std::atomic<CommitCodeFunction> original_commit_code{nullptr};
std::atomic<void*> hooked_commit_address{nullptr};
std::atomic<void*> trampoline_storage{nullptr};

void emit_absolute_jump(std::uint8_t* output, const void* destination) noexcept {
    output[0] = 0x48;
    output[1] = 0xb8; // mov rax, imm64
    const auto address = reinterpret_cast<std::uint64_t>(destination);
    std::memcpy(output + 2, &address, sizeof(address));
    output[10] = 0xff;
    output[11] = 0xe0; // jmp rax
}

bool find_relocatable_prologue(std::uint8_t* function, std::size_t& patch_length,
                               std::string& error) {
    MEMORY_BASIC_INFORMATION region{};
    if (!::VirtualQuery(function, &region, sizeof(region)) ||
        region.State != MEM_COMMIT ||
        (region.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                           PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0) {
        error = "ART CommitCode symbol is not in committed executable memory";
        return false;
    }
    const auto region_end = reinterpret_cast<std::uintptr_t>(region.BaseAddress) +
        region.RegionSize;
    const auto address = reinterpret_cast<std::uintptr_t>(function);
    if (address >= region_end || region_end - address < 12) {
        error = "ART CommitCode prologue is truncated at its executable mapping";
        return false;
    }

    ZydisDecoder decoder{};
    if (!ZYAN_SUCCESS(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
                                       ZYDIS_STACK_WIDTH_64))) {
        error = "Cannot initialize the x86-64 decoder for the ART JIT hook";
        return false;
    }
    patch_length = 0;
    while (patch_length < 12) {
        ZydisDecodedInstruction instruction{};
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
        const auto available = (std::min)(std::size_t{15},
            static_cast<std::size_t>(region_end - address - patch_length));
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, function + patch_length,
                available, &instruction, operands)) || !instruction.length) {
            error = "ART CommitCode prologue contains an undecodable instruction";
            return false;
        }
        if (instruction.meta.category == ZYDIS_CATEGORY_CALL ||
            instruction.meta.category == ZYDIS_CATEGORY_COND_BR ||
            instruction.meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
            error = "ART CommitCode prologue contains relative control flow";
            return false;
        }
        for (std::uint8_t index = 0; index < instruction.operand_count; ++index) {
            const auto& operand = operands[index];
            if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY &&
                (operand.mem.base == ZYDIS_REGISTER_RIP ||
                 operand.mem.base == ZYDIS_REGISTER_EIP)) {
                error = "ART CommitCode prologue contains a PC-relative memory operand";
                return false;
            }
            if (operand.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && operand.imm.is_relative) {
                error = "ART CommitCode prologue contains a relative immediate";
                return false;
            }
        }
        patch_length += instruction.length;
    }
    return true;
}

const std::uint8_t* __attribute__((sysv_abi)) CommitCodeHook(
        void* self, const std::uint8_t* reserved_code, std::size_t reserved_size,
        const std::uint8_t* code, std::size_t code_size,
        const std::uint8_t* stack_map) noexcept {
    const auto original = original_commit_code.load(std::memory_order_acquire);
    if (!original) return nullptr;
    const auto* committed = original(self, reserved_code, reserved_size,
                                     code, code_size, stack_map);
    if (!committed) return nullptr;

    const auto generation = winand_guest_jit_publish_producer_code(
        const_cast<std::uint8_t*>(committed), code_size, code_size);
    if (!generation) {
        static std::atomic<unsigned> rejection_reports{0};
        if (rejection_reports.fetch_add(1, std::memory_order_relaxed) < 8) {
            std::fprintf(stderr,
                "[WinAnd WUGE ART adapter] Rejected unverified JIT method %p (%zu bytes); "
                "ART will not publish its entrypoint.\n", committed, code_size);
        }
        return nullptr;
    }
    return committed;
}

} // namespace

bool InstallArtJitPublicationAdapter(void* mapped_commit_code,
                                    std::string& error) {
    error.clear();
    if (!mapped_commit_code) {
        error = "The stock ART CommitCode symbol was not found";
        return false;
    }
    if (hooked_commit_address.load(std::memory_order_acquire) == mapped_commit_code)
        return true;
    if (hooked_commit_address.load(std::memory_order_acquire)) {
        error = "A different ART CommitCode implementation is already hooked";
        return false;
    }

    auto* target = static_cast<std::uint8_t*>(mapped_commit_code);
    std::size_t patch_length = 0;
    if (!find_relocatable_prologue(target, patch_length, error)) return false;

    auto* trampoline = static_cast<std::uint8_t*>(::VirtualAlloc(
        nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!trampoline) {
        error = "Cannot allocate the ART CommitCode trampoline";
        return false;
    }
    std::memcpy(trampoline, target, patch_length);
    emit_absolute_jump(trampoline + patch_length, target + patch_length);
    DWORD previous = 0;
    if (!::VirtualProtect(trampoline, 4096, PAGE_EXECUTE_READ, &previous) ||
        !::FlushInstructionCache(::GetCurrentProcess(), trampoline, patch_length + 12)) {
        ::VirtualFree(trampoline, 0, MEM_RELEASE);
        error = "Cannot make the ART CommitCode trampoline executable";
        return false;
    }

    const auto original = reinterpret_cast<CommitCodeFunction>(trampoline);
    original_commit_code.store(original, std::memory_order_release);
    trampoline_storage.store(trampoline, std::memory_order_release);

    DWORD target_protection = 0;
    if (!::VirtualProtect(target, patch_length, PAGE_EXECUTE_READWRITE,
                          &target_protection)) {
        original_commit_code.store(nullptr, std::memory_order_release);
        trampoline_storage.store(nullptr, std::memory_order_release);
        ::VirtualFree(trampoline, 0, MEM_RELEASE);
        error = "Cannot make stock ART CommitCode writable for the runtime hook";
        return false;
    }

    std::uint8_t patch[32];
    if (patch_length > sizeof(patch)) {
        DWORD ignored = 0;
        ::VirtualProtect(target, patch_length, target_protection, &ignored);
        original_commit_code.store(nullptr, std::memory_order_release);
        trampoline_storage.store(nullptr, std::memory_order_release);
        ::VirtualFree(trampoline, 0, MEM_RELEASE);
        error = "ART CommitCode prologue is too large for the validated hook patch";
        return false;
    }
    emit_absolute_jump(patch, reinterpret_cast<const void*>(&CommitCodeHook));
    std::memset(patch + 12, 0x90, patch_length - 12);
    const std::array<std::uint8_t, 32> original_bytes = [&] {
        std::array<std::uint8_t, 32> bytes{};
        std::memcpy(bytes.data(), target, patch_length);
        return bytes;
    }();
    std::memcpy(target, patch, patch_length);
    const bool flushed = ::FlushInstructionCache(
        ::GetCurrentProcess(), target, patch_length);
    DWORD ignored = 0;
    const bool protection_restored = ::VirtualProtect(
        target, patch_length, target_protection, &ignored) != FALSE;
    if (!flushed || !protection_restored) {
        DWORD writable = 0;
        bool original_restored = false;
        if (::VirtualProtect(target, patch_length, PAGE_EXECUTE_READWRITE, &writable)) {
            std::memcpy(target, original_bytes.data(), patch_length);
            const bool restore_flushed = ::FlushInstructionCache(
                ::GetCurrentProcess(), target, patch_length) != FALSE;
            const bool restore_protection = ::VirtualProtect(
                target, patch_length, target_protection, &ignored) != FALSE;
            original_restored = restore_flushed && restore_protection;
        }
        if (original_restored) {
            original_commit_code.store(nullptr, std::memory_order_release);
            trampoline_storage.store(nullptr, std::memory_order_release);
            ::VirtualFree(trampoline, 0, MEM_RELEASE);
        } else {
            // A stale instruction-cache line may still contain the jump. Keep
            // its target alive even though launch falls back with JIT disabled.
            hooked_commit_address.store(target, std::memory_order_release);
        }
        error = "Cannot complete the stock ART CommitCode runtime hook";
        return false;
    }
    hooked_commit_address.store(target, std::memory_order_release);
    return true;
}

} // namespace winand::runtime
