#include "elf_image.h"

#include <cstring>
#include <limits>

namespace winand::elf {
namespace {

bool read(std::span<const char> bytes, std::uint64_t offset, unsigned width,
          std::uint64_t& value) noexcept {
    if (width > 8 || offset > bytes.size() || width > bytes.size() - offset)
        return false;
    value = 0;
    for (unsigned index = 0; index < width; ++index)
        value |= static_cast<std::uint64_t>(
            static_cast<unsigned char>(bytes[static_cast<std::size_t>(offset) + index]))
            << (index * 8);
    return true;
}

bool slice(std::span<const char> bytes, std::uint64_t offset, std::uint64_t size,
           std::span<const char>& result) noexcept {
    if (offset > bytes.size() || size > bytes.size() - offset) return false;
    result = bytes.subspan(static_cast<std::size_t>(offset),
                           static_cast<std::size_t>(size));
    return true;
}

bool name_matches(std::span<const char> strings, std::uint64_t offset,
                  std::string_view name) noexcept {
    if (offset >= strings.size() || name.size() >= strings.size() - offset)
        return false;
    const auto* candidate = strings.data() + static_cast<std::size_t>(offset);
    return candidate[name.size()] == '\0' &&
        std::memcmp(candidate, name.data(), name.size()) == 0;
}

} // namespace

void* FindLocalElfFunction(std::span<const char> file, void* mapping_base,
                           std::string_view name) noexcept {
    if (!mapping_base || name.empty() || file.size() < 64 ||
        std::memcmp(file.data(), "\x7f" "ELF", 4) != 0 ||
        static_cast<unsigned char>(file[4]) != 2 ||
        static_cast<unsigned char>(file[5]) != 1 ||
        static_cast<unsigned char>(file[6]) != 1 ||
        static_cast<unsigned char>(file[16]) != 3 ||
        static_cast<unsigned char>(file[18]) != 62)
        return nullptr;

    std::uint64_t section_offset = 0, section_entry_size = 0, section_count = 0;
    if (!read(file, 40, 8, section_offset) ||
        !read(file, 58, 2, section_entry_size) ||
        !read(file, 60, 2, section_count) || section_entry_size != 64 ||
        !section_count || section_count > 65535 ||
        section_count > std::numeric_limits<std::uint64_t>::max() / section_entry_size)
        return nullptr;
    std::span<const char> sections;
    if (!slice(file, section_offset, section_count * section_entry_size, sections))
        return nullptr;

    std::uint64_t program_offset = 0, program_entry_size = 0, program_count = 0;
    if (!read(file, 32, 8, program_offset) ||
        !read(file, 54, 2, program_entry_size) ||
        !read(file, 56, 2, program_count) || program_entry_size != 56 ||
        !program_count || program_count > 65535 ||
        program_count > std::numeric_limits<std::uint64_t>::max() / program_entry_size)
        return nullptr;
    std::span<const char> programs;
    if (!slice(file, program_offset, program_count * program_entry_size, programs))
        return nullptr;

    void* result = nullptr;
    for (std::uint64_t section_index = 0; section_index < section_count; ++section_index) {
        const auto section = sections.subspan(
            static_cast<std::size_t>(section_index * section_entry_size), 64);
        std::uint64_t type = 0, offset = 0, size = 0, link = 0, entry_size = 0;
        if (!read(section, 4, 4, type) || type != 2 ||
            !read(section, 24, 8, offset) || !read(section, 32, 8, size) ||
            !read(section, 40, 4, link) || !read(section, 56, 8, entry_size) ||
            entry_size != 24 || size % entry_size || link >= section_count)
            continue;

        const auto strings_section = sections.subspan(
            static_cast<std::size_t>(link * section_entry_size), 64);
        std::uint64_t strings_type = 0, strings_offset = 0, strings_size = 0;
        if (!read(strings_section, 4, 4, strings_type) || strings_type != 3 ||
            !read(strings_section, 24, 8, strings_offset) ||
            !read(strings_section, 32, 8, strings_size))
            continue;
        std::span<const char> symbols, strings;
        if (!slice(file, offset, size, symbols) ||
            !slice(file, strings_offset, strings_size, strings))
            continue;

        for (std::uint64_t symbol_offset = 0; symbol_offset < symbols.size();
             symbol_offset += entry_size) {
            std::uint64_t name_offset = 0, info = 0, section_index_value = 0;
            std::uint64_t value = 0, function_size = 0;
            if (!read(symbols, symbol_offset, 4, name_offset) ||
                !read(symbols, symbol_offset + 4, 1, info) ||
                !read(symbols, symbol_offset + 6, 2, section_index_value) ||
                !read(symbols, symbol_offset + 8, 8, value) ||
                !read(symbols, symbol_offset + 16, 8, function_size) ||
                (info & 0xf) != 2 || (info >> 4) != 0 || !section_index_value ||
                section_index_value >= section_count || !value || !function_size)
                continue;

            if (!name_matches(strings, name_offset, name)) continue;

            bool executable = false;
            for (std::uint64_t program_index = 0; program_index < program_count;
                 ++program_index) {
                const auto program = programs.subspan(
                    static_cast<std::size_t>(program_index * program_entry_size), 56);
                std::uint64_t program_type = 0, flags = 0, virtual_address = 0;
                std::uint64_t memory_size = 0;
                if (!read(program, 0, 4, program_type) || program_type != 1 ||
                    !read(program, 4, 4, flags) || !(flags & 1) ||
                    !read(program, 16, 8, virtual_address) ||
                    !read(program, 40, 8, memory_size) || value < virtual_address)
                    continue;
                const auto displacement = value - virtual_address;
                if (displacement <= memory_size && function_size <= memory_size - displacement) {
                    executable = true;
                    break;
                }
            }
            if (!executable) return nullptr;
            const auto base = reinterpret_cast<std::uintptr_t>(mapping_base);
            if (value > std::numeric_limits<std::uintptr_t>::max() - base)
                return nullptr;
            auto* candidate = reinterpret_cast<void*>(base + value);
            if (result && result != candidate) return nullptr;
            result = candidate;
        }
    }
    return result;
}

} // namespace winand::elf
