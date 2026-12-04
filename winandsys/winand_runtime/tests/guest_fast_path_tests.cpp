#include "winand/guest_syscall_fast_path.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>

int main() {
    using winand::elf::BuildGuestSyscallCallPatch;
    using winand::elf::IsFusibleGuestSyscall;

    const std::array<unsigned char, 7> fused{0xb8, 0x3c, 0, 0, 0, 0x0f, 0x05};
    if (!IsFusibleGuestSyscall(fused, 0x1000, {}))
        throw std::runtime_error("mov eax, imm32; syscall should be fusible");
    const std::array<uint64_t, 1> interior_target{0x1004};
    if (IsFusibleGuestSyscall(fused, 0x1000, interior_target))
        throw std::runtime_error("a branch target inside the fused sequence must prevent fusion");
    if (!IsFusibleGuestSyscall(fused, 0x1000, std::array<uint64_t, 1>{0x1007}))
        throw std::runtime_error("a branch target after the fused sequence must not prevent fusion");

    const auto patch = BuildGuestSyscallCallPatch(0x1000, 0x2000);
    if (patch[0] != 0xe8 || patch[5] != 0x90 || patch[6] != 0x90 ||
        static_cast<int32_t>(patch[1] | (patch[2] << 8) | (patch[3] << 16) | (patch[4] << 24)) != 0xffb)
        throw std::runtime_error("fused syscall call patch has the wrong rel32 displacement or padding");

    std::cout << "guest fast-path planning passed\n";
}
