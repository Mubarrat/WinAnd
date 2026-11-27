#include "elf_image.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace winand::elf {
namespace {

using Bytes = std::span<const char>;

Bytes Slice(Bytes bytes, std::uint64_t start, std::uint64_t size) {
    if (start > bytes.size() || size > bytes.size() - start)
        throw std::runtime_error("ELF range is outside the file");
    return bytes.subspan(static_cast<size_t>(start), static_cast<size_t>(size));
}

std::uint64_t Number(Bytes bytes, size_t offset, size_t width) {
    const auto field = Slice(bytes, offset, width);
    std::uint64_t result = 0;
    for (size_t index = 0; index < width; ++index)
        result |= std::uint64_t(static_cast<unsigned char>(field[index])) << (index * 8);
    return result;
}

std::string_view Text(Bytes strings, std::uint64_t offset) {
    if (offset >= strings.size())
        throw std::runtime_error("Invalid ELF string offset");
    const auto tail = strings.subspan(static_cast<size_t>(offset));
    const auto* end = static_cast<const char*>(std::memchr(tail.data(), 0, tail.size()));
    if (!end)
        throw std::runtime_error("Unterminated ELF string");
    return {tail.data(), static_cast<size_t>(end - tail.data())};
}

struct Segment {
    std::uint64_t offset;
    std::uint64_t address;
    std::uint64_t file_size;
    std::uint64_t memory_size;
    unsigned flags;
};

struct File {
    Bytes bytes;
    std::vector<Segment> segments;
    Bytes dynamic;

    explicit File(Bytes image) : bytes(image) {
        if (bytes.size() < 64 || std::string_view(bytes.data(), 4) != "\x7f" "ELF" ||
            Number(bytes, 4, 1) != 2 || Number(bytes, 5, 1) != 1 || Number(bytes, 6, 1) != 1 ||
            Number(bytes, 16, 2) != 3 || Number(bytes, 18, 2) != 62)
            throw std::runtime_error("Expected a little-endian x86-64 ELF shared object");
        const auto count = Number(bytes, 56, 2);
        if (!count || Number(bytes, 54, 2) != 56)
            throw std::runtime_error("Invalid ELF program header table");
        const auto headers = Slice(bytes, Number(bytes, 32, 8), count * 56);
        for (size_t index = 0; index < count; ++index) {
            const auto entry = headers.subspan(index * 56, 56);
            const auto type = Number(entry, 0, 4);
            const auto offset = Number(entry, 8, 8);
            const auto size = Number(entry, 32, 8);
            if (type == 1) {
                const auto memory = Number(entry, 40, 8);
                if (size > memory)
                    throw std::runtime_error("Invalid ELF load segment size");
                Slice(bytes, offset, size);
                segments.push_back({offset, Number(entry, 16, 8), size, memory,
                                    static_cast<unsigned>(Number(entry, 4, 4))});
            } else if (type == 2) {
                dynamic = Slice(bytes, offset, size);
            } else if (type == 7) {
                throw std::runtime_error("ELF module requires Linux TLS");
            }
        }
        if (segments.empty() || dynamic.size() < 16 || dynamic.size() % 16)
            throw std::runtime_error("ELF load or dynamic table is missing");
        for (size_t index = 0; index < dynamic.size(); index += 16) {
            switch (Number(dynamic, index, 8)) {
            case 0: return;
            case 1: case 12: case 13: case 17: case 18:
            case 22: case 25: case 26: case 32:
            case 0x6000000f: case 0x60000011:
                throw std::runtime_error("ELF module requires imports, initialization, or unsupported relocations");
            }
        }
        throw std::runtime_error("Unterminated ELF dynamic table");
    }

    Bytes At(std::uint64_t address, std::uint64_t size) const {
        for (const auto& segment : segments) {
            if (address >= segment.address && address - segment.address <= segment.file_size &&
                size <= segment.file_size - (address - segment.address))
                return Slice(bytes, segment.offset + address - segment.address, size);
        }
        throw std::runtime_error("ELF virtual address is not backed by file data");
    }

    std::uint64_t Tag(std::uint64_t tag) const {
        for (size_t index = 0; index < dynamic.size(); index += 16) {
            const auto type = Number(dynamic, index, 8);
            if (!type)
                break;
            if (type == tag)
                return Number(dynamic, index + 8, 8);
        }
        return 0;
    }
};

std::uint64_t RoundUp(std::uint64_t value, std::uint64_t page) {
    return (value + page - 1) / page * page;
}

} // namespace

Image::Image(Bytes bytes, ResolveFunction resolve) {
    File file(bytes);
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const std::uint64_t page = system.dwPageSize;
    constexpr std::uint64_t limit = 256 * 1024 * 1024;
    std::ranges::sort(file.segments, {}, &Segment::address);
    std::uint64_t end = 0;
    for (const auto& segment : file.segments) {
        if (!segment.memory_size)
            continue;
        if (segment.address > limit || segment.memory_size > limit - segment.address ||
            segment.address / page * page < end || (segment.flags & 3) == 3)
            throw std::runtime_error("Unsupported ELF segment alignment, extent, or permissions");
        end = RoundUp(segment.address + segment.memory_size, page);
    }
    memory_ = VirtualAlloc(nullptr, static_cast<size_t>(end), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory_)
        throw std::runtime_error("Cannot allocate ELF module memory");

    try {
        auto* base = static_cast<char*>(memory_);
        const auto segment_at = [&](std::uint64_t address, std::uint64_t size, unsigned flags) {
            return std::ranges::any_of(file.segments, [&](const Segment& segment) {
                return (segment.flags & flags) == flags && address >= segment.address &&
                    address - segment.address < segment.memory_size &&
                    size <= segment.memory_size - (address - segment.address);
            });
        };
        for (const auto& segment : file.segments) {
            if (segment.file_size)
                std::memcpy(base + segment.address, bytes.data() + segment.offset, static_cast<size_t>(segment.file_size));
        }

        const auto rela_size = file.Tag(8);
        if (rela_size) {
            if (file.Tag(9) != 24 || rela_size % 24)
                throw std::runtime_error("Invalid ELF RELA table");
            const auto entries = file.At(file.Tag(7), rela_size);
            for (size_t offset = 0; offset < entries.size(); offset += 24) {
                const auto address = Number(entries, offset, 8);
                const auto addend = Number(entries, offset + 16, 8);
                if (Number(entries, offset + 8, 8) != 8 || !segment_at(address, 8, 2) || !segment_at(addend, 1, 0))
                    throw std::runtime_error("Unsupported ELF relocation");
                const auto relocated = reinterpret_cast<std::uintptr_t>(base + addend);
                std::memcpy(base + address, &relocated, sizeof(relocated));
            }
        }

        const auto relr_address = file.Tag(36);
        const auto android_relr_address = file.Tag(0x6fffe000);
        if (relr_address || android_relr_address) {
            const auto size = file.Tag(relr_address ? 35 : 0x6fffe001);
            const auto width = file.Tag(relr_address ? 37 : 0x6fffe003);
            if ((relr_address && android_relr_address) || width != 8 || !size || size % 8)
                throw std::runtime_error("Invalid ELF RELR table");
            const auto entries = file.At(relr_address ? relr_address : android_relr_address, size);
            std::uint64_t next = 0;
            const auto relocate = [&](std::uint64_t address) {
                if (address % 8 || !segment_at(address, 8, 2))
                    throw std::runtime_error("Invalid ELF RELR target");
                std::uint64_t addend;
                std::memcpy(&addend, base + address, sizeof(addend));
                if (!segment_at(addend, 1, 0))
                    throw std::runtime_error("Invalid ELF RELR addend");
                const auto value = reinterpret_cast<std::uintptr_t>(base + addend);
                std::memcpy(base + address, &value, sizeof(value));
            };
            for (size_t offset = 0; offset < entries.size(); offset += 8) {
                const auto entry = Number(entries, offset, 8);
                if (!(entry & 1)) {
                    if (entry < next)
                        throw std::runtime_error("Unordered ELF RELR target");
                    relocate(entry);
                    next = entry + 8;
                    continue;
                }
                if (!next || next > limit)
                    throw std::runtime_error("Invalid ELF RELR bitmap");
                for (unsigned bit = 1; bit < 64; ++bit) {
                    if ((entry >> bit) & 1)
                        relocate(next + (bit - 1) * 8);
                }
                next += 63 * 8;
            }
        }

        const auto count = Number(file.At(file.Tag(4), 8), 4, 4);
        if (!file.Tag(4) || file.Tag(11) != 24)
            throw std::runtime_error("Expected a SysV ELF dynamic symbol table");
        const auto symbols = file.At(file.Tag(6), count * 24);
        const auto strings = file.At(file.Tag(5), file.Tag(10));
        const auto plt_size = file.Tag(2);
        if (plt_size) {
            if (!resolve || file.Tag(20) != 7 || plt_size % 24)
                throw std::runtime_error("ELF PLT imports require a System V resolver and a RELA table");
            const auto entries = file.At(file.Tag(23), plt_size);
            for (size_t offset = 0; offset < entries.size(); offset += 24) {
                const auto address = Number(entries, offset, 8);
                const auto info = Number(entries, offset + 8, 8);
                const auto index = info >> 32;
                if (static_cast<std::uint32_t>(info) != 7 || !index || index >= count ||
                    Number(entries, offset + 16, 8) || !segment_at(address, 8, 2))
                    throw std::runtime_error("Unsupported ELF PLT relocation");
                const auto symbol = symbols.subspan(static_cast<size_t>(index) * 24, 24);
                const auto type = Number(symbol, 4, 1);
                if ((type != 0x10 && type != 0x12) || Number(symbol, 6, 2))
                    throw std::runtime_error("Unsupported ELF import symbol");
                const auto name = Text(strings, Number(symbol, 0, 4));
                const auto function = resolve(name);
                if (!function)
                    throw std::runtime_error("Unresolved ELF function: " + std::string(name));
                const auto target = reinterpret_cast<std::uintptr_t>(function);
                std::memcpy(base + address, &target, sizeof(target));
            }
        }
        for (size_t offset = 0; offset < symbols.size(); offset += 24) {
            if (Number(symbols, offset + 4, 1) != 0x12 || !Number(symbols, offset + 6, 2))
                continue;
            const auto address = Number(symbols, offset + 8, 8);
            if (!segment_at(address, 1, 1))
                throw std::runtime_error("ELF function is outside executable memory");
            functions_.emplace_back(Text(strings, Number(symbols, offset, 4)), base + address);
        }

        DWORD previous = 0;
        if (!VirtualProtect(base, static_cast<size_t>(end), PAGE_NOACCESS, &previous))
            throw std::runtime_error("Cannot restrict ELF image memory");
        for (const auto& segment : file.segments) {
            if (!segment.memory_size)
                continue;
            const auto start = segment.address / page * page;
            const auto length = RoundUp(segment.address + segment.memory_size, page) - start;
            const DWORD protection = (segment.flags & 1) ? PAGE_EXECUTE_READ :
                                     (segment.flags & 2) ? PAGE_READWRITE : PAGE_READONLY;
            if (!VirtualProtect(base + start, static_cast<size_t>(length), protection, &previous))
                throw std::runtime_error("Cannot protect ELF load segment");
        }
        if (!FlushInstructionCache(GetCurrentProcess(), memory_, static_cast<size_t>(end)))
            throw std::runtime_error("Cannot flush ELF instruction cache");
    } catch (...) {
        VirtualFree(memory_, 0, MEM_RELEASE);
        throw;
    }
}

Image::~Image() {
    VirtualFree(memory_, 0, MEM_RELEASE);
}

void* Image::FindFunction(std::string_view name) const {
    for (const auto& [symbol, address] : functions_)
        if (symbol == name)
            return address;
    return nullptr;
}

} // namespace winand::elf
