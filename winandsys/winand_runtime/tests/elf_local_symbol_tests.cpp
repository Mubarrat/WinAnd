#include "elf_image.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition) {
    if (!condition) throw std::runtime_error("local ELF symbol assertion failed");
}

void put(std::vector<char>& bytes, std::size_t offset, std::uint64_t value,
         unsigned width) {
    for (unsigned index = 0; index < width; ++index)
        bytes.at(offset + index) = static_cast<char>(value >> (index * 8));
}

void put_section(std::vector<char>& bytes, std::size_t offset, std::uint32_t type,
                 std::uint64_t file_offset, std::uint64_t size, std::uint32_t link,
                 std::uint64_t entry_size, std::uint64_t address = 0,
                 std::uint64_t flags = 0) {
    put(bytes, offset + 4, type, 4);
    put(bytes, offset + 8, flags, 8);
    put(bytes, offset + 16, address, 8);
    put(bytes, offset + 24, file_offset, 8);
    put(bytes, offset + 32, size, 8);
    put(bytes, offset + 40, link, 4);
    put(bytes, offset + 56, entry_size, 8);
}

std::vector<char> make_elf() {
    std::vector<char> bytes(0x500);
    std::memcpy(bytes.data(), "\x7f" "ELF", 4);
    bytes[4] = 2; bytes[5] = 1; bytes[6] = 1;
    put(bytes, 16, 3, 2);
    put(bytes, 18, 62, 2);
    put(bytes, 32, 64, 8);
    put(bytes, 54, 56, 2);
    put(bytes, 56, 1, 2);
    put(bytes, 40, 0x200, 8);
    put(bytes, 58, 64, 2);
    put(bytes, 60, 5, 2);

    // One executable PT_LOAD: file offset 0x400 maps at guest VA 0x1000.
    put(bytes, 64, 1, 4);
    put(bytes, 68, 5, 4);
    put(bytes, 72, 0x400, 8);
    put(bytes, 80, 0x1000, 8);
    put(bytes, 96, 0x20, 8);
    put(bytes, 104, 0x20, 8);

    constexpr std::size_t sections = 0x200;
    put_section(bytes, sections + 64, 3, 0x300, 1, 0, 0); // unused strtab
    put_section(bytes, sections + 128, 2, 0x340, 48, 3, 24);
    put_section(bytes, sections + 192, 3, 0x380, 15, 0, 0);
    put_section(bytes, sections + 256, 1, 0x400, 0x20, 0, 0, 0x1000, 6);

    std::memcpy(bytes.data() + 0x380, "\0jit_commit\0bad\0", 16);
    // Symbol 1 is STB_LOCAL/STT_FUNC, defined in executable section 4.
    put(bytes, 0x340 + 24, 1, 4);
    bytes[0x340 + 24 + 4] = 2;
    put(bytes, 0x340 + 24 + 6, 4, 2);
    put(bytes, 0x340 + 24 + 8, 0x1008, 8);
    put(bytes, 0x340 + 24 + 16, 4, 8);
    return bytes;
}

void finds_only_defined_local_functions_in_executable_load_segments() {
    using winand::elf::FindLocalElfFunction;
    auto bytes = make_elf();
    std::array<char, 0x2000> mapping{};
    require(FindLocalElfFunction(bytes, mapping.data(), "jit_commit") ==
            mapping.data() + 0x1008);
    require(FindLocalElfFunction(bytes, mapping.data(), "missing") == nullptr);

    // A local object with the same name is not a function candidate.
    bytes[0x340 + 24 + 4] = 1;
    require(FindLocalElfFunction(bytes, mapping.data(), "jit_commit") == nullptr);
}

void rejects_stripped_malformed_and_non_executable_symbols() {
    using winand::elf::FindLocalElfFunction;
    std::array<char, 0x2000> mapping{};
    auto stripped = make_elf();
    put(stripped, 60, 0, 2);
    require(FindLocalElfFunction(stripped, mapping.data(), "jit_commit") == nullptr);

    auto malformed = make_elf();
    put(malformed, 58, 32, 2);
    require(FindLocalElfFunction(malformed, mapping.data(), "jit_commit") == nullptr);

    auto outside_text = make_elf();
    put(outside_text, 0x340 + 24 + 8, 0x1100, 8);
    require(FindLocalElfFunction(outside_text, mapping.data(), "jit_commit") == nullptr);

    require(FindLocalElfFunction(make_elf(), nullptr, "jit_commit") == nullptr);
}

} // namespace

int main(int argc, char** argv) {
    try {
        finds_only_defined_local_functions_in_executable_load_segments();
        rejects_stripped_malformed_and_non_executable_symbols();
        if (argc == 3) {
            std::ifstream stream(argv[1], std::ios::binary);
            require(stream.good());
            stream.seekg(0, std::ios::end);
            const auto file_size = stream.tellg();
            require(file_size > 0);
            std::vector<char> file(static_cast<std::size_t>(file_size));
            stream.seekg(0, std::ios::beg);
            stream.read(file.data(), static_cast<std::streamsize>(file.size()));
            require(stream.good());
            auto* const base = reinterpret_cast<void*>(std::uintptr_t{0x10000000});
            require(winand::elf::FindLocalElfFunction(file, base, argv[2]) != nullptr);
        } else {
            require(argc == 1);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
