#include "elf_image.h"
#include "libc/tls.h"
#include "winand/mapped_image.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <set>
#include <stdexcept>

namespace winand::elf {
namespace {

using Bytes = std::span<const char>;
using Init = void (BIONIC_CALL *)();

struct InitializerFault {
    DWORD code;
    uintptr_t instruction;
    uintptr_t accessed;
};

int capture_initializer_fault(InitializerFault* fault, const EXCEPTION_RECORD* record) {
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        record->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    fault->code = record->ExceptionCode;
    fault->instruction = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
    if (record->NumberParameters >= 2) fault->accessed = record->ExceptionInformation[1];
    return EXCEPTION_EXECUTE_HANDLER;
}

bool run_initializer(Init initializer, InitializerFault* fault) {
    __try {
        initializer();
        return true;
    } __except(capture_initializer_fault(fault, GetExceptionInformation()->ExceptionRecord)) {
        return false;
    }
}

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

struct Relocation {
    std::uint64_t address = 0;
    std::uint64_t info = 0;
    std::uint64_t addend = 0;
};

std::uint64_t ReadSleb(Bytes& bytes) {
    std::uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        if (bytes.empty()) break;
        const auto byte = static_cast<unsigned char>(bytes.front());
        bytes = bytes.subspan(1);
        if (shift == 63 && byte != 0 && byte != 0x7f) break;
        value |= std::uint64_t(byte & 0x7f) << shift;
        if (!(byte & 0x80)) {
            if ((byte & 0x40) && shift < 57) value |= ~std::uint64_t{0} << (shift + 7);
            return value;
        }
    }
    throw std::runtime_error("Invalid signed LEB128 in Android packed relocations");
}

void AppendAndroidRela(Bytes bytes, std::vector<Relocation>& entries) {
    if (bytes.size() < 4 || std::string_view(bytes.data(), 4) != "APS2")
        throw std::runtime_error("Invalid Android packed relocation signature");
    bytes = bytes.subspan(4);
    const auto count = ReadSleb(bytes);
    Relocation entry{ReadSleb(bytes)};
    if (count > 4 * 1024 * 1024)
        throw std::runtime_error("Android packed relocation count exceeds the loader limit");
    for (std::uint64_t done = 0; done < count;) {
        const auto group = ReadSleb(bytes);
        const auto flags = ReadSleb(bytes);
        if (!group || group > count - done || flags > 15 || ((flags & 4) && !(flags & 8)))
            throw std::runtime_error("Invalid Android packed relocation group");
        const auto delta = (flags & 2) ? ReadSleb(bytes) : 0;
        if (flags & 1) entry.info = ReadSleb(bytes);
        if (!(flags & 8)) entry.addend = 0;
        if (flags & 4) entry.addend += ReadSleb(bytes);
        for (std::uint64_t index = 0; index < group; ++index) {
            entry.address += (flags & 2) ? delta : ReadSleb(bytes);
            if (!(flags & 1)) entry.info = ReadSleb(bytes);
            if ((flags & 8) && !(flags & 4)) entry.addend += ReadSleb(bytes);
            entries.push_back(entry);
        }
        done += group;
    }
    if (!bytes.empty()) throw std::runtime_error("Trailing bytes in Android packed relocations");
}

struct File {
    Bytes headers;
    Bytes bytes;
    std::vector<Segment> segments;
    Bytes dynamic;
    struct Tls {
        std::uint64_t address;
        std::uint64_t initialized;
        std::uint64_t size;
        std::uint64_t alignment;
    };
    std::optional<Tls> tls;

    explicit File(Bytes image) : bytes(image) {
        if (bytes.size() < 64 || std::string_view(bytes.data(), 4) != "\x7f" "ELF" ||
            Number(bytes, 4, 1) != 2 || Number(bytes, 5, 1) != 1 || Number(bytes, 6, 1) != 1 ||
            Number(bytes, 16, 2) != 3 || Number(bytes, 18, 2) != 62)
            throw std::runtime_error("Expected a little-endian x86-64 ELF shared object");
        const auto count = Number(bytes, 56, 2);
        if (!count || Number(bytes, 54, 2) != 56)
            throw std::runtime_error("Invalid ELF program header table");
        headers = Slice(bytes, Number(bytes, 32, 8), count * 56);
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
                const auto address = Number(entry, 16, 8);
                const auto memory = Number(entry, 40, 8);
                const auto alignment = (std::max)(Number(entry, 48, 8), std::uint64_t{1});
                if (tls || !memory || size > memory || memory > 256 * 1024 * 1024 ||
                    !std::has_single_bit(alignment) ||
                    address % alignment || alignment > 65536)
                    throw std::runtime_error("Invalid ELF TLS segment");
                Slice(bytes, offset, size);
                tls = Tls{address, size, memory, alignment};
            }
        }
        if (segments.empty() || dynamic.size() < 16 || dynamic.size() % 16)
            throw std::runtime_error("ELF load or dynamic table is missing");
        for (size_t index = 0; index < dynamic.size(); index += 16) {
            switch (Number(dynamic, index, 8)) {
            case 0: return;
            case 32:
                throw std::runtime_error("ELF shared object declares an unsupported pre-initializer array");
            case 17: case 18: case 22: case 0x6000000f:
                throw std::runtime_error("ELF module requires unsupported REL or text relocations");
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

std::uint64_t DynamicSymbolCount(const File& file) {
    if (const auto sysv_hash = file.Tag(4))
        return Number(file.At(sysv_hash, 8), 4, 4);

    constexpr std::uint64_t gnu_hash_tag = 0x6ffffef5;
    const auto hash_address = file.Tag(gnu_hash_tag);
    if (!hash_address)
        throw std::runtime_error("ELF dynamic symbol table has no SysV or GNU hash");

    const auto header = file.At(hash_address, 16);
    const auto bucket_count = Number(header, 0, 4);
    const auto first_symbol = Number(header, 4, 4);
    const auto bloom_count = Number(header, 8, 4);
    if (!bucket_count || !first_symbol || !std::has_single_bit(bloom_count))
        throw std::runtime_error("Invalid ELF GNU hash header");

    const auto buckets_offset = 16 + bloom_count * 8;
    const auto chains_offset = buckets_offset + bucket_count * 4;
    if (hash_address > UINT64_MAX - chains_offset)
        throw std::runtime_error("ELF GNU hash address overflows");
    const auto buckets = file.At(hash_address, chains_offset).subspan(
        static_cast<size_t>(buckets_offset));

    // GNU hash groups symbols by bucket. The last nonempty chain ends at the last symbol.
    std::uint64_t last_bucket = 0;
    for (size_t offset = 0; offset < buckets.size(); offset += 4) {
        const auto bucket = Number(buckets, offset, 4);
        if (bucket && bucket < first_symbol)
            throw std::runtime_error("Invalid ELF GNU hash bucket");
        last_bucket = (std::max)(last_bucket, bucket);
    }
    if (!last_bucket) return first_symbol;

    for (auto index = last_bucket; index <= UINT32_MAX; ++index) {
        const auto offset = chains_offset + (index - first_symbol) * 4;
        if (hash_address > UINT64_MAX - offset)
            throw std::runtime_error("ELF GNU hash chain address overflows");
        if (Number(file.At(hash_address + offset, 4), 0, 4) & 1) return index + 1;
    }
    throw std::runtime_error("Unterminated ELF GNU hash chain");
}

std::vector<std::string> ReadNeededLibraries(const File& file) {
    std::vector<std::string> result;
    const auto strings = file.At(file.Tag(5), file.Tag(10));
    for (size_t offset = 0; offset < file.dynamic.size(); offset += 16) {
        const auto tag = Number(file.dynamic, offset, 8);
        if (!tag) break;
        if (tag != 1) continue;
        result.emplace_back(Text(strings, Number(file.dynamic, offset + 8, 8)));
    }
    return result;
}

} // namespace

std::vector<std::string> Image::NeededLibraries(Bytes bytes) {
    return ReadNeededLibraries(File(bytes));
}

Image::Image(Bytes bytes, ResolveFunction resolve, LoadDependency load_dependency,
             std::string_view guest_path, ReportMissingImport report_missing,
             Initialization initialization, ResolveTls resolve_tls) : path_(guest_path) {
    File file(bytes);
    const auto strings = file.At(file.Tag(5), file.Tag(10));
    for (const auto& dependency : ReadNeededLibraries(file)) {
        if (!load_dependency) {
            throw std::runtime_error("ELF dependency requires a loader: " + std::string(dependency));
        }
        load_dependency(dependency);
    }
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
                    address - segment.address <= segment.memory_size &&
                    size <= segment.memory_size - (address - segment.address);
            });
        };
        if (!file.Tag(6) || file.Tag(11) != 24)
            throw std::runtime_error("Invalid ELF dynamic symbol table");
        const auto count = DynamicSymbolCount(file);
        const auto symbols = file.At(file.Tag(6), count * 24);
        std::set<std::string_view> missing_symbols;
        const auto symbol_address = [&](std::uint64_t index) -> std::uintptr_t {
            if (!index || index >= count) throw std::runtime_error("Invalid ELF symbol index");
            const auto symbol = symbols.subspan(static_cast<size_t>(index) * 24, 24);
            const auto kind = Number(symbol, 4, 1);
            const auto section = Number(symbol, 6, 2);
            const auto value = Number(symbol, 8, 8);
            const auto name = Text(strings, Number(symbol, 0, 4));
            if ((kind & 0xf) > 2) throw std::runtime_error("Unsupported ELF symbol: " + std::string(name));
            if (section == 0xfff1) return value; // SHN_ABS
            if (section) {
                if (!segment_at(value, 1, (kind & 0xf) == 2 ? 1 : 0))
                    throw std::runtime_error("ELF symbol is outside loadable memory: " + std::string(name));
                return reinterpret_cast<std::uintptr_t>(base + value);
            }
            const auto address = name == "__tls_get_addr" ? reinterpret_cast<void*>(&__tls_get_addr)
                                                           : (resolve ? resolve(name) : nullptr);
            if (!address && (kind >> 4) != 2)
                missing_symbols.insert(name);
            return reinterpret_cast<std::uintptr_t>(address);
        };
        for (const auto& segment : file.segments) {
            if (segment.file_size)
                std::memcpy(base + segment.address, bytes.data() + segment.offset, static_cast<size_t>(segment.file_size));
        }

        const auto rela_size = file.Tag(8);
        std::vector<Relocation> rela;
        if (rela_size) {
            if (file.Tag(9) != 24 || rela_size % 24)
                throw std::runtime_error("Invalid ELF RELA table");
            const auto entries = file.At(file.Tag(7), rela_size);
            for (size_t offset = 0; offset < entries.size(); offset += 24) {
                rela.push_back({Number(entries, offset, 8), Number(entries, offset + 8, 8),
                                Number(entries, offset + 16, 8)});
            }
        }
        const auto android_rela = file.Tag(0x60000011);
        const auto android_rela_size = file.Tag(0x60000012);
        if (android_rela || android_rela_size) {
            if (!android_rela || !android_rela_size || rela_size)
                throw std::runtime_error("Invalid Android packed RELA table");
            AppendAndroidRela(file.At(android_rela, android_rela_size), rela);
        }
        for (const auto& [address, info, addend] : rela) {
            const auto kind = static_cast<std::uint32_t>(info);
            if (kind == 16 || kind == 17) continue;
            if (!segment_at(address, 8, 2))
                throw std::runtime_error("ELF relocation target is not writable");
            std::uintptr_t relocated;
            if (info == 8 && segment_at(addend, 0, 0)) {
                relocated = reinterpret_cast<std::uintptr_t>(base + addend);
            } else if (kind == 1 || (kind == 6 && !addend)) {
                relocated = symbol_address(info >> 32) + addend;
            } else {
                throw std::runtime_error("Unsupported ELF relocation type " + std::to_string(kind));
            }
            std::memcpy(base + address, &relocated, sizeof(relocated));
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
                if (!segment_at(addend, 0, 0))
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

        if (file.tls && file.tls->size) {
            const auto& tls = *file.tls;
            if (tls.initialized && !segment_at(tls.address, tls.initialized, 0))
                throw std::runtime_error("ELF TLS segment is outside loadable memory");
            if (tls.initialized) file.At(tls.address, tls.initialized);
            tls_module_ = winand_tls_register(tls.initialized ? base + tls.address : nullptr,
                                              tls.initialized, tls.size, tls.alignment);
            if (!tls_module_) throw std::runtime_error("Cannot register ELF TLS module");
            tls_size_ = tls.size;
        }
        for (const auto& [address, info, addend] : rela) {
            constexpr std::uint32_t dtpmod = 16, dtpoff = 17;
            const auto kind = static_cast<std::uint32_t>(info);
            if (kind != dtpmod && kind != dtpoff) continue;
            const auto index = info >> 32;
            if (!segment_at(address, 8, 2) || index >= count || (kind == dtpmod && addend))
                throw std::runtime_error("Invalid ELF TLS relocation");
            std::optional<TlsSymbol> definition = TlsSymbol{tls_module_, 0, tls_size_};
            if (index) {
                const auto symbol = symbols.subspan(static_cast<size_t>(index) * 24, 24);
                const auto symbol_info = Number(symbol, 4, 1);
                if ((symbol_info & 0xf) != 6)
                    throw std::runtime_error("ELF TLS relocation references a non-TLS symbol");
                if (Number(symbol, 6, 2)) {
                    definition->offset = Number(symbol, 8, 8);
                } else {
                    const auto name = Text(strings, Number(symbol, 0, 4));
                    definition = resolve_tls ? resolve_tls(name) : std::nullopt;
                    if (!definition && (symbol_info >> 4) != 2) missing_symbols.insert(name);
                }
            }
            std::uint64_t value = kind == dtpoff ? addend : 0;
            if (definition) {
                if (!definition->module || definition->offset >= definition->block_size)
                    throw std::runtime_error("ELF TLS relocation has no valid TLS block");
                value = kind == dtpmod ? definition->module : definition->offset + addend;
                if (kind == dtpoff && value >= definition->block_size)
                    throw std::runtime_error("Invalid ELF TLS relocation addend");
            }
            std::memcpy(base + address, &value, sizeof(value));
        }
        const auto plt_size = file.Tag(2);
        if (plt_size) {
            if (file.Tag(20) != 7 || plt_size % 24)
                throw std::runtime_error("ELF PLT imports require a RELA table");
            const auto entries = file.At(file.Tag(23), plt_size);
            for (size_t offset = 0; offset < entries.size(); offset += 24) {
                const auto address = Number(entries, offset, 8);
                const auto info = Number(entries, offset + 8, 8);
                const auto index = info >> 32;
                if (static_cast<std::uint32_t>(info) != 7 || !index || index >= count ||
                    Number(entries, offset + 16, 8) || !segment_at(address, 8, 2))
                    throw std::runtime_error("Unsupported ELF PLT relocation");
                const auto target = symbol_address(index);
                std::memcpy(base + address, &target, sizeof(target));
            }
        }
        if (report_missing) {
            for (const auto name : missing_symbols) report_missing(name);
        } else if (!missing_symbols.empty()) {
            std::string message = "Unresolved ELF symbols (" + std::to_string(missing_symbols.size()) + "):";
            for (const auto name : missing_symbols) message += "\n  " + std::string(name);
            throw std::runtime_error(message);
        }
        for (size_t offset = 0; offset < symbols.size(); offset += 24) {
            const auto info = Number(symbols, offset + 4, 1);
            const auto kind = info & 0xf;
            const auto binding = info >> 4;
            const auto visibility = Number(symbols, offset + 5, 1) & 3;
            if ((kind != 1 && kind != 2 && kind != 6) || (binding != 1 && binding != 2) ||
                (visibility != 0 && visibility != 3) || !Number(symbols, offset + 6, 2))
                continue;
            const auto address = Number(symbols, offset + 8, 8);
            if (kind == 6) {
                if (!tls_module_ || address >= tls_size_)
                    throw std::runtime_error("ELF TLS export is outside its TLS block");
                tls_symbols_.emplace_back(Text(strings, Number(symbols, offset, 4)), address);
                continue;
            }
            if (!segment_at(address, 1, kind == 2 ? 1 : 0))
                throw std::runtime_error("ELF export is outside loadable memory");
            auto& exports = kind == 2 ? functions_ : objects_;
            exports.push_back({std::string(Text(strings, Number(symbols, offset, 4))),
                base + address, Number(symbols, offset + 16, 8)});
        }

        // The import audit exposes symbol addresses for dependency lookup only.
        if (report_missing) return;

        std::vector<std::uintptr_t> initializers;
        const auto collect_initializer = [&](std::uintptr_t pointer) {
            if (!pointer || pointer == UINTPTR_MAX) return;
            const auto image_base = reinterpret_cast<std::uintptr_t>(base);
            if (pointer < image_base || !segment_at(pointer - image_base, 1, 1))
                throw std::runtime_error("ELF initializer is outside executable memory");
            initializers.push_back(pointer);
        };
        if (const auto init = file.Tag(12)) {
            if (!segment_at(init, 1, 1)) throw std::runtime_error("Invalid ELF DT_INIT");
            collect_initializer(reinterpret_cast<std::uintptr_t>(base + init));
        }
        if (const auto length = file.Tag(27)) {
            const auto address = file.Tag(25);
            if (length % 8 || !segment_at(address, length, 4))
                throw std::runtime_error("Invalid ELF initializer array");
            for (size_t offset = 0; offset < length; offset += 8) {
                std::uintptr_t entry;
                std::memcpy(&entry, base + address + offset, sizeof(entry));
                collect_initializer(entry);
            }
        }

        DWORD previous = 0;
        std::vector<winand_image_segment> regions;
        if (!VirtualProtect(base, static_cast<size_t>(end), PAGE_NOACCESS, &previous))
            throw std::runtime_error("Cannot restrict ELF image memory");
        for (const auto& segment : file.segments) {
            if (!segment.memory_size)
                continue;
            const auto start = segment.address / page * page;
            const auto length = RoundUp(segment.address + segment.memory_size, page) - start;
            load_ranges_.emplace_back(start, length);
            const DWORD protection = (segment.flags & 1) ? PAGE_EXECUTE_READ :
                                     (segment.flags & 2) ? PAGE_READWRITE : PAGE_READONLY;
            if (!VirtualProtect(base + start, static_cast<size_t>(length), protection, &previous))
                throw std::runtime_error("Cannot protect ELF load segment");
            if (!guest_path.empty() && segment.file_size) {
                const auto mapped_start = reinterpret_cast<std::uintptr_t>(base + start);
                const auto backed_length = RoundUp(segment.address + segment.file_size, page) - start;
                regions.push_back({mapped_start, mapped_start + backed_length,
                    segment.offset / page * page});
            }
        }
        if (!FlushInstructionCache(GetCurrentProcess(), memory_, static_cast<size_t>(end)))
            throw std::runtime_error("Cannot flush ELF instruction cache");
        if (!regions.empty()) {
            const std::string path(guest_path);
            if (winand_register_image(memory_, path.c_str(), regions.data(), regions.size()) != 0)
                throw std::runtime_error("Cannot register ELF load segments");
            registered_ = true;
        }
        if (winand_register_phdrs(memory_, path_.c_str(), file.headers.data(),
                static_cast<uint16_t>(file.headers.size() / 56), tls_module_, FindFunction("__cfi_check")) != 0)
            throw std::runtime_error("Cannot register ELF program headers");
        phdrs_registered_ = true;
        initializers_ = std::move(initializers);
        if (initialization == Initialization::immediate) Initialize();
    } catch (...) {
        Release();
        throw;
    }
}

void Image::Initialize() {
    if (initializers_.empty()) return;
    std::vector<std::uintptr_t> entries;
    entries.swap(initializers_);
    const winand::GuestFsScope tls;
    const auto base = reinterpret_cast<uintptr_t>(memory_);
    for (const auto entry : entries) {
        InitializerFault fault{};
        if (run_initializer(reinterpret_cast<Init>(entry), &fault)) continue;
        AddressInfo location{};
        const auto pc = DescribeAddress(reinterpret_cast<void*>(fault.instruction), location)
            ? std::format("image+{:#x}", fault.instruction - base)
            : std::format("{:#x}", fault.instruction);
        throw std::runtime_error(std::format(
            "ELF initializer in {} at image+{:#x} faulted ({:#010x}, PC {}, accessed {:#x})",
            path_, entry - base, fault.code, pc, fault.accessed));
    }
}

Image::~Image() {
    Release();
}

void Image::Release() noexcept {
    if (phdrs_registered_) {
        winand_unregister_phdrs(memory_);
        return;
    }
    if (registered_) winand_unregister_image(memory_);
    if (tls_module_) winand_tls_unregister(tls_module_);
    VirtualFree(memory_, 0, MEM_RELEASE);
}

void* Image::FindFunction(std::string_view name) const {
    for (const auto& symbol : functions_)
        if (symbol.name == name)
            return symbol.address;
    return nullptr;
}

void* Image::FindSymbol(std::string_view name) const {
    if (auto* function = FindFunction(name)) return function;
    for (const auto& symbol : objects_) {
        if (symbol.name == name) return symbol.address;
    }
    return nullptr;
}

std::optional<Image::TlsSymbol> Image::FindTlsSymbol(std::string_view name) const {
    for (const auto& [symbol, offset] : tls_symbols_) {
        if (symbol == name) return TlsSymbol{tls_module_, offset, tls_size_};
    }
    return std::nullopt;
}

bool Image::DescribeAddress(const void* address, AddressInfo& result) const noexcept {
    const auto pointer = reinterpret_cast<std::uintptr_t>(address);
    const auto base = reinterpret_cast<std::uintptr_t>(memory_);
    if (pointer < base) return false;
    const auto offset = pointer - base;
    if (std::ranges::none_of(load_ranges_, [&](const auto& range) {
            return offset >= range.first && offset - range.first < range.second;
        })) return false;

    result = {path_.c_str(), memory_, nullptr, nullptr};
    std::uintptr_t nearest = 0;
    for (const auto* symbols : {&functions_, &objects_}) {
        for (const auto& symbol : *symbols) {
            const auto start = reinterpret_cast<std::uintptr_t>(symbol.address);
            if (start <= pointer && start > nearest &&
                (pointer == start || pointer - start < symbol.size)) {
                nearest = start;
                result.symbol_name = symbol.name.c_str();
                result.symbol_address = symbol.address;
            }
        }
    }
    return true;
}

} // namespace winand::elf
