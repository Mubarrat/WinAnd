#include "elf_image.h"
#include "guest_execution_admission_test_helpers.h"

#include <Windows.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

extern "C" long long __attribute__((sysv_abi)) WinAndEglAbiProbe(
    long long a, long long b, long long c, long long d, long long e, double f) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + static_cast<long long>(f * 10.0);
}

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<char> ReadFile(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    Check(static_cast<bool>(stream), "Cannot open guest ABI fixture");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

} // namespace

int main(int argc, char** argv) {
    try {
        Check(argc == 2, "Usage: winand_guest_abi_bridge_tests fixture.so");
        const auto bytes = ReadFile(argv[1]);
        winand::elf::Image image(bytes, winand::runtime::test::CreateVerifiedEmptyAdmission(bytes),
            [](std::string_view symbol) -> void* {
            if (symbol == "winand_egl_abi_probe")
                return reinterpret_cast<void*>(&WinAndEglAbiProbe);
            return nullptr;
        });
        using GuestCall = long long (__attribute__((sysv_abi)) *)(
            long long, long long, long long, long long, long long, double);
        const auto call = reinterpret_cast<GuestCall>(
            image.FindFunction("guest_abi_bridge_fixture"));
        Check(call != nullptr, "Guest ABI fixture export is missing");
        Check(call(1, 2, 3, 4, 5, 6.5) == 120,
              "Guest SysV call did not preserve integer, stack, and floating arguments");
        std::puts("Guest ELF SysV call reached a Windows-host bridge function");
        return 0;
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "guest ABI bridge test failed: %s\n", failure.what());
        return 1;
    }
}
