#include "guest_fs_patch.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>

using winand::elf::BuildGuestFsLookupPatch;

static void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

int main() {
    try {
        constexpr uintptr_t helper = 0x00007ff612345678;
        constexpr unsigned char load[] = {0x64, 0x48, 0x8b, 0x04, 0x25, 0x28, 0, 0, 0};
        constexpr std::array<unsigned char, 9> expected{
            0xe9, 0xfb, 0x0f, 0, 0, 0x90, 0x90, 0x90, 0x90};
        const auto translated = BuildGuestFsLookupPatch(
            load, 0x1000, 0x2000, helper, winand::elf::kGuestFsBaseCtxOffset);
        Check(translated.instruction == expected, "Incorrect FS site jump");
        Check(translated.thunk_size > 0 && translated.thunk_size <= translated.thunk.size(),
              "Unexpected shared-backend FS thunk size");
        Check(translated.helper_fixup + sizeof(helper) <= translated.thunk_size,
              "FS helper fixup is outside the thunk");
        uintptr_t emitted_helper = 0;
        std::memcpy(&emitted_helper, translated.thunk.data() + translated.helper_fixup,
                    sizeof(emitted_helper));
        Check(emitted_helper == helper, "FS thunk has the wrong helper address");

        auto self_load = std::to_array(load);
        self_load[5] = 0;
        const auto self_patch = BuildGuestFsLookupPatch(
            self_load, 0x1000, 0x2000, helper, winand::elf::kGuestFsBaseCtxOffset);
        Check(translated.thunk_size == self_patch.thunk_size + 7,
              "FS zero-displacement load must omit the displacement LEA");
        Check(self_patch.helper_fixup + sizeof(helper) <= self_patch.thunk_size,
              "Zero-displacement FS helper fixup is outside the thunk");
        std::memcpy(&emitted_helper,
                    self_patch.thunk.data() + self_patch.helper_fixup,
                    sizeof(emitted_helper));
        Check(emitted_helper == helper,
              "Zero-displacement FS thunk has the wrong helper address");

        for (unsigned reg = 0; reg < 16; ++reg) {
            if (reg == 4) continue;
            auto bytes = std::to_array(load);
            bytes[1] = static_cast<unsigned char>(0x48 | ((reg >> 3) << 2));
            bytes[3] = static_cast<unsigned char>(((reg & 7) << 3) | 4);
            const auto patch = BuildGuestFsLookupPatch(
                bytes, 0x2000, 0x3000, 0, winand::elf::kGuestFsBaseCtxOffset);
            Check(patch.helper_fixup + sizeof(uintptr_t) <= patch.thunk_size,
                  "Prepared FS helper fixup is outside the thunk");
            uintptr_t placeholder = 1;
            std::memcpy(&placeholder, patch.thunk.data() + patch.helper_fixup,
                        sizeof(placeholder));
            Check(placeholder == 0, "Prepared FS helper address was not left unbound");
        }

        const auto reject = [&](auto bytes, uint64_t address, uint64_t thunk,
                                uintptr_t helper_address, uint32_t fs_off) {
            try { (void)BuildGuestFsLookupPatch(bytes, address, thunk, helper_address, fs_off); }
            catch (const std::runtime_error&) { return; }
            throw std::runtime_error("Accepted invalid guest FS patch");
        };
        reject(std::to_array(load), 0x1000, 0x2000, helper, UINT32_MAX);
        auto bad_reg = std::to_array(load);
        bad_reg[3] = 0x24;
        reject(bad_reg, 0x1000, 0x2000, helper, 0);
        auto bad_off = std::to_array(load);
        bad_off[5] = 96;
        reject(bad_off, 0x1000, 0x2000, helper, 0);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
