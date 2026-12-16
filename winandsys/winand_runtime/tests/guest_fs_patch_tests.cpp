#include "guest_fs_patch.h"

#include <algorithm>
#include <iostream>

using winand::elf::BuildGuestFsAnchorPatch;
using winand::elf::BuildGuestFsPatch;
using winand::elf::kGuestThreadAnchorTebBase;

static void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

int main() {
    try {
        constexpr uint64_t layout = (uint64_t{3} << 32) | 32;
        constexpr unsigned char load[] = {0x64, 0x48, 0x8b, 0x04, 0x25, 0x28, 0, 0, 0};
        const auto patch = BuildGuestFsPatch(load, 0x1000, 0x2000, layout);
        constexpr std::array<unsigned char, 9> expected{0xe9, 0xfb, 0x0f, 0, 0, 0x90, 0x90, 0x90, 0x90};
        constexpr unsigned char body[] = {
            0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0, 0, 0,
            0x48, 0x8b, 0x80, 24, 0, 0, 0,
            0x48, 0x8b, 0x80, 72, 0, 0, 0,
            0xe9, 0xed, 0xef, 0xff, 0xff,
        };
        Check(patch.instruction == expected, "Incorrect FS site jump");
        Check(patch.thunk_size == sizeof(body), "Incorrect FS thunk size");
        Check(std::equal(std::begin(body), std::end(body), patch.thunk.begin()), "Incorrect FS thunk bytes");
        // Every non-RSP destination including R12 (which requires a SIB).
        for (unsigned reg = 0; reg < 16; ++reg) {
            if (reg == 4) continue;
            auto bytes = std::to_array(load);
            bytes[1] = static_cast<unsigned char>(0x48 | ((reg >> 3) << 2));
            bytes[3] = static_cast<unsigned char>(((reg & 7) << 3) | 4);
            for (unsigned offset = 0; offset <= 88; offset += 8) {
                bytes[5] = static_cast<unsigned char>(offset);
                const auto translated = BuildGuestFsPatch(bytes, 0x2000, 0x1000, layout);
                Check(translated.thunk_size == (reg == 12 ? 30u : 28u), "Unexpected register thunk size");
            }
        }
        const auto reject = [&](auto bytes, uint64_t address, uint64_t thunk, uint64_t tls) {
            try { BuildGuestFsPatch(bytes, address, thunk, tls); }
            catch (const std::runtime_error&) { return; }
            throw std::runtime_error("Accepted invalid FS patch");
        };
        auto invalid = std::to_array(load);
        invalid[3] = 0x24;
        reject(invalid, 0x1000, 0x2000, layout);
        invalid = std::to_array(load);
        invalid[5] = 96;
        reject(invalid, 0x1000, 0x2000, layout);
        invalid = std::to_array(load);
        invalid[2] = 0x89;
        reject(invalid, 0x1000, 0x2000, layout);
        reject(std::to_array(load), 0x1000, 0x100000000, layout);
        reject(std::to_array(load), 0x1000, 0x2000, UINT64_MAX);

        // WUGE anchor variant: anchor index 3 -> disp 0x1480 + 24 = 0x1498.
        constexpr uint32_t anchor_disp = kGuestThreadAnchorTebBase + 3 * 8;
        const auto anchored = BuildGuestFsAnchorPatch(load, 0x1000, 0x2000, anchor_disp, 0);
        constexpr unsigned char anchor_body[] = {
            0x65, 0x48, 0x8b, 0x04, 0x25, 0x98, 0x14, 0, 0,       // mov rax, gs:[0x1498]
            0x48, 0x8b, 0x80, 0, 0, 0, 0,                        // mov rax, [rax+0]
            0x48, 0x8b, 0x80, 40, 0, 0, 0,                       // mov rax, [rax+40] (slot 5)
            0xe9, 0xed, 0xef, 0xff, 0xff,                        // jmp back
        };
        Check(anchored.instruction == expected, "Incorrect anchor FS site jump");
        Check(anchored.thunk_size == sizeof(anchor_body), "Incorrect anchor FS thunk size");
        Check(std::equal(std::begin(anchor_body), std::end(anchor_body), anchored.thunk.begin()),
              "Incorrect anchor FS thunk bytes");

        // fs:0 fast case: the result IS guest_fs_base, so the third load is
        // elided (Bionic TLS_SLOT_SELF invariant).
        auto self_load = std::to_array(load);
        self_load[5] = 0;
        const auto self_patch = BuildGuestFsAnchorPatch(self_load, 0x1000, 0x2000, anchor_disp, 0);
        Check(self_patch.thunk_size == 9 + 7 + 5, "fs:0 anchor thunk must elide the final load");

        // Every non-RSP destination: size accounts for the R12 SIB byte and
        // for the elided final load at offset 0.
        for (unsigned reg = 0; reg < 16; ++reg) {
            if (reg == 4) continue;
            auto bytes = std::to_array(load);
            bytes[1] = static_cast<unsigned char>(0x48 | ((reg >> 3) << 2));
            bytes[3] = static_cast<unsigned char>(((reg & 7) << 3) | 4);
            for (unsigned offset = 0; offset <= 88; offset += 8) {
                bytes[5] = static_cast<unsigned char>(offset);
                const auto translated =
                    BuildGuestFsAnchorPatch(bytes, 0x2000, 0x1000, anchor_disp, 0);
                const size_t want = (reg == 12 ? 30u : 28u) -
                                    (offset == 0 ? (reg == 12 ? 8u : 7u) : 0u);
                Check(translated.thunk_size == want, "Unexpected anchor register thunk size");
            }
        }
        const auto reject_anchor = [&](auto bytes, uint64_t address, uint64_t thunk,
                                       uint32_t disp, uint32_t fs_off) {
            try { BuildGuestFsAnchorPatch(bytes, address, thunk, disp, fs_off); }
            catch (const std::runtime_error&) { return; }
            throw std::runtime_error("Accepted invalid anchor FS patch");
        };
        reject_anchor(std::to_array(load), 0x1000, 0x2000, anchor_disp, UINT32_MAX);
        // The absolute SIB disp32 is sign-extended in 64-bit mode. A value
        // above INT32_MAX would address below the TEB base, not a positive
        // inline TLS slot, and must be rejected before emitting the thunk.
        reject_anchor(std::to_array(load), 0x1000, 0x2000,
                      static_cast<uint32_t>(INT32_MAX) + 1u, 0);
        reject_anchor(std::to_array(load), 0x1000, 0x2000, UINT32_MAX, 0);
        auto bad_reg = std::to_array(load);
        bad_reg[3] = 0x24;
        reject_anchor(bad_reg, 0x1000, 0x2000, anchor_disp, 0);
        auto bad_off = std::to_array(load);
        bad_off[5] = 96;
        reject_anchor(bad_off, 0x1000, 0x2000, anchor_disp, 0);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
