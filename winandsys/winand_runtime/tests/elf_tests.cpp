#include "elf_image.h"
#include "package_file.h"

#include <iostream>
#include <stdexcept>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2)
        return 1;
    try {
        // Arrange
        const winand::PackageFile file(argv[1]);
        const winand::elf::Image module(file.bytes());
        using Answer = int (__attribute__((sysv_abi)) *)(int, int);
        const auto answer = reinterpret_cast<Answer>(module.FindFunction("fixture_answer"));

        // Act
        const auto result = answer ? answer(3, 5) : 0;
        bool truncated_rejected = false;
        try {
            const winand::elf::Image invalid(file.bytes().first(24));
        } catch (const std::runtime_error&) {
            truncated_rejected = true;
        }

        // Assert
        if (result != 42 || module.FindFunction("absent") || !truncated_rejected)
            throw std::runtime_error("ELF handoff, relocation, or rejection failed");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
