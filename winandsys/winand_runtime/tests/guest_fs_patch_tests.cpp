#include "guest_fs_patch.h"

#include <algorithm>
#include <iostream>

using winand::elf::BuildGuestFsPatch;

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
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
