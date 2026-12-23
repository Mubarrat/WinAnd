#include "elf_image.h"
#include "elf_debug_mapping.h"
#include "elf_unwind_ranges.h"
#include "elf_unwind_cfi.h"
#include "elf_page_protection.h"
#include "elf_plt_ranges.h"
#include "winand/guest_instruction_decoder.h"
#include "winand/guest_instruction_translation.h"
#include "winand/guest_segment_base_thunk.h"
#include "winand/guest_code_translator.h"
#include "winand/guest_syscall_fast_path.h"
#include "winand/guest_syscall_instruction.h"
#include "libc/tls.h"
#include "libc/guest_code_identity.h"
#include "libc/link.h"
#include "winand/mapped_image.h"
#include "winand/guest_syscall.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <tuple>
#include <vector>

namespace winand::elf {
namespace {

using Bytes = std::span<const char>;
using Init = void (BIONIC_CALL *)();

bool ProfileElf() noexcept {
    wchar_t value[2]{};
    return ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF", value, 2) == 1 && value[0] == L'1';
}

// Aggregate restore-constructor phase timings (microseconds), printed
// once by the last timed image via an atexit-style flush is overkill;
// instead each phase accumulates into process statics and the caller
// (bundle restore) is expected to have enough images for the totals
// to be readable from the final [WinAnd ELF phases] line per image
// when WINAND_PROFILE_ELF_PHASES=1.
bool ProfileElfPhases() noexcept {
    wchar_t value[2]{};
    return ::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF_PHASES", value, 2) == 1 && value[0] == L'1';
}
struct RestorePhaseTotals {
    std::uint64_t alloc_us = 0, copy_us = 0, fixup_us = 0, symbols_us = 0,
                  protect_us = 0, register_us = 0;
    std::uint64_t images = 0;
};

bool replacement_branches_to_thunk(const Image::PreparedTlsPatch& patch,
                                   std::uint64_t address,
                                   std::uint64_t target,
                                   std::size_t length) noexcept {
    if (length < 5 || length > patch.replacement.size()) return false;
    std::size_t branch_offset = 0;
    while (branch_offset < length && patch.replacement[branch_offset] == 0x90)
        ++branch_offset;
    if (branch_offset + 5 > length) return false;
    const auto opcode = patch.replacement[branch_offset];
    if (opcode != 0xe8 && opcode != 0xe9) return false;
    if (opcode == 0xe8 && branch_offset + 5 != length) return false;
    if (!std::all_of(patch.replacement.begin() + branch_offset + 5,
                     patch.replacement.begin() + length,
                     [](unsigned char byte) { return byte == 0x90; })) return false;

    const auto branch_delta = branch_offset + 5;
    if (address > UINT64_MAX - branch_delta) return false;
    const auto branch_end = address + branch_delta;
    std::int32_t displacement{};
    std::memcpy(&displacement, patch.replacement.data() + branch_offset + 1,
                sizeof(displacement));
    if (displacement >= 0) {
        const auto delta = static_cast<std::uint32_t>(displacement);
        return branch_end <= UINT64_MAX - delta && branch_end + delta == target;
    }
    const auto delta = static_cast<std::uint64_t>(-static_cast<std::int64_t>(displacement));
    return branch_end >= delta && branch_end - delta == target;
}

RestorePhaseTotals& PhaseTotals() {
    static RestorePhaseTotals totals;
    return totals;
}

std::mutex& PhaseTotalsMutex() {
    static std::mutex mutex;
    return mutex;
}
} // namespace

void PrintPhaseTotalsIfRequested() {
    if (!ProfileElfPhases()) return;
    RestorePhaseTotals t;
    {
        const std::lock_guard lock(PhaseTotalsMutex());
        t = PhaseTotals();
    }
    std::fprintf(stderr,
        "[WinAnd ELF phases] images=%llu alloc=%lluus copy=%lluus fixups=%lluus "
        "symbols=%lluus protect=%lluus register=%lluus\n",
        static_cast<unsigned long long>(t.images),
        static_cast<unsigned long long>(t.alloc_us),
        static_cast<unsigned long long>(t.copy_us),
        static_cast<unsigned long long>(t.fixup_us),
        static_cast<unsigned long long>(t.symbols_us),
        static_cast<unsigned long long>(t.protect_us),
        static_cast<unsigned long long>(t.register_us));
    std::fflush(stderr);
}

bool DisableProfiledImportCache() noexcept {
    wchar_t value[2]{};
    return ::GetEnvironmentVariableW(L"WINAND_DISABLE_ELF_IMPORT_CACHE", value, 2) == 1 &&
        value[0] == L'1';
}

std::mutex syscall_traps_mutex;
std::set<uintptr_t> syscall_traps;

LONG CALLBACK HandleGuestSyscall(EXCEPTION_POINTERS* exception) {
    if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    auto& cpu = *exception->ContextRecord;
    {
        const std::lock_guard lock(syscall_traps_mutex);
        if (!syscall_traps.contains(cpu.Rip)) return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto result = winand_guest_raw_syscall(
        cpu.Rax, cpu.Rdi, cpu.Rsi, cpu.Rdx, cpu.R10, cpu.R8, cpu.R9);
    cpu.Rax = static_cast<uint64_t>(result);
    cpu.Rip += 2;
    cpu.Rcx = cpu.Rip;
    cpu.R11 = cpu.EFlags;
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct GuestSyscallHandler {
    void* registration = AddVectoredExceptionHandler(1, HandleGuestSyscall);
    ~GuestSyscallHandler() {
        if (registration) RemoveVectoredExceptionHandler(registration);
    }
};

extern "C" int64_t DispatchDirectGuestSyscall(uint64_t* registers) noexcept {
    // The generated bridge passes the saved x64 register frame in this order:
    // r15..r8, rdi, rsi, rbp, rbx, rdx, rcx, rax, rflags, return address.
    const auto result = winand_guest_raw_syscall(
        static_cast<int64_t>(registers[14]), registers[8], registers[9], registers[12],
        registers[5], registers[7], registers[6]);
    registers[4] = registers[15]; // SYSCALL clobbers R11 with the original flags.
    registers[13] = registers[16] + 2; // Resume after the two-byte syscall in the 7-byte site.
    return result;
}

struct InitializerFault {
    DWORD code = 0;
    uintptr_t instruction = 0;
    uintptr_t accessed = 0;
    ULONG_PTR access_kind = 0;
    CONTEXT context{};
    std::array<uint8_t, 16> instruction_bytes{};
    SIZE_T instruction_bytes_read = 0;
};

int capture_initializer_fault(InitializerFault* fault, EXCEPTION_POINTERS* exception) {
    if (!fault || !exception || !exception->ExceptionRecord || !exception->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto* const record = exception->ExceptionRecord;
    if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        record->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    fault->code = record->ExceptionCode;
    fault->instruction = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
    fault->context = *exception->ContextRecord;
    if (record->NumberParameters >= 2) {
        fault->access_kind = record->ExceptionInformation[0];
        fault->accessed = record->ExceptionInformation[1];
    }
    ::ReadProcessMemory(::GetCurrentProcess(),
        reinterpret_cast<const void*>(fault->instruction),
        fault->instruction_bytes.data(), fault->instruction_bytes.size(),
        &fault->instruction_bytes_read);
    return EXCEPTION_EXECUTE_HANDLER;
}

bool run_initializer(const void* guest_initializer, InitializerFault* fault) {
    const size_t caller_depth = winand_guest_jit_call_depth();
    // Initializer addresses come from the guest ELF image. Resolve them through
    // the same generation-aware dispatcher as every other registered static
    // ELF callback; calling the mapped guest address directly bypasses the
    // immutable shadow and its execution lease.
    auto* const shadow_entry = winand_guest_jit_call_begin(guest_initializer);
    if (!shadow_entry) {
        fault->code = ERROR_INVALID_ADDRESS;
        fault->instruction = reinterpret_cast<uintptr_t>(guest_initializer);
        fault->accessed = 0;
        return false;
    }

    __try {
        reinterpret_cast<Init>(shadow_entry)();
        winand_guest_jit_call_end();
        return true;
    } __except(capture_initializer_fault(fault, GetExceptionInformation())) {
        // SEH bypasses normal C++ scope cleanup. Retire every nested guest-call
        // lease on this thread before the loader reports the initializer fault.
        winand_guest_jit_cleanup_to_depth(caller_depth);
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

struct LocalGuestCodeRange {
    std::uint64_t address;
    std::uint64_t size;
};

std::vector<LocalGuestCodeRange> ReadLocalGuestCodeRanges(Bytes bytes) {
    const auto section_offset = Number(bytes, 40, 8);
    const auto section_entry_size = Number(bytes, 58, 2);
    std::uint64_t section_count = Number(bytes, 60, 2);
    if (!section_offset || !section_entry_size) {
        std::vector<LocalGuestCodeRange> result;
        for (const auto& [begin, end] :
                detail::ReadEhFrameFunctionRangesFromProgramHeaders(bytes)) {
            if (begin < end) result.push_back({begin, end - begin});
        }
        for (const auto& [begin, end] :
                detail::ReadPltFunctionRangesFromProgramHeaders(bytes)) {
            if (begin < end) result.push_back({begin, end - begin});
        }
        std::ranges::sort(result, {}, &LocalGuestCodeRange::address);
        std::vector<LocalGuestCodeRange> merged;
        for (const auto& range : result) {
            if (!merged.empty() && range.address <=
                    merged.back().address + merged.back().size) {
                const auto end = (std::max)(merged.back().address + merged.back().size,
                    range.address + range.size);
                merged.back().size = end - merged.back().address;
            } else {
                merged.push_back(range);
            }
        }
        return merged;
    }
    if (section_entry_size != 64 || section_offset > bytes.size() ||
        section_entry_size > bytes.size() - section_offset)
        throw std::runtime_error("Invalid ELF section table for WUGE code ranges");
    if (!section_count) section_count = Number(bytes, section_offset + 32, 8);
    if (!section_count || section_count >
            (bytes.size() - section_offset) / section_entry_size)
        throw std::runtime_error("Truncated ELF section table for WUGE code ranges");

    struct Section {
        std::uint32_t name_offset;
        std::uint32_t type;
        std::uint64_t flags;
        std::uint64_t address;
        std::uint64_t offset;
        std::uint64_t size;
        std::uint32_t link;
        std::uint64_t entry_size;
    };
    std::vector<Section> sections;
    sections.reserve(static_cast<size_t>(section_count));
    for (std::uint64_t index = 0; index < section_count; ++index) {
        const auto header = section_offset + index * section_entry_size;
        sections.push_back({static_cast<std::uint32_t>(Number(bytes, header, 4)),
            static_cast<std::uint32_t>(Number(bytes, header + 4, 4)),
            Number(bytes, header + 8, 8), Number(bytes, header + 16, 8),
            Number(bytes, header + 24, 8), Number(bytes, header + 32, 8),
            static_cast<std::uint32_t>(Number(bytes, header + 40, 4)),
            Number(bytes, header + 56, 8)});
    }

    auto section_names_index = Number(bytes, 62, 2);
    if (section_names_index == 0xffff)
        section_names_index = sections.front().link;
    Bytes section_names{};
    if (section_names_index) {
        if (section_names_index >= sections.size())
            throw std::runtime_error("Invalid ELF section-name table for WUGE code ranges");
        const auto& names = sections[static_cast<size_t>(section_names_index)];
        if (names.type != 3 || names.offset > bytes.size() ||
            names.size > bytes.size() - names.offset)
            throw std::runtime_error("Truncated ELF section-name table for WUGE code ranges");
        section_names = Slice(bytes, names.offset, names.size);
    }

    struct Symbol {
        std::uint32_t section;
        std::uint64_t address;
        std::uint64_t size;
        std::uint8_t binding;
        std::uint8_t type;
    };
    std::vector<Symbol> symbols;
    constexpr std::uint32_t kSymbolTable = 2;
    constexpr std::uint8_t kNoType = 0;
    constexpr std::uint8_t kFunction = 2;
    constexpr std::uint8_t kLocalBinding = 0;
    constexpr std::uint8_t kGlobalBinding = 1;
    constexpr std::uint8_t kWeakBinding = 2;
    for (const auto& table : sections) {
        if (table.type != kSymbolTable || !table.size) continue;
        if (table.entry_size != 24 || table.size % table.entry_size ||
            table.offset > bytes.size() || table.size > bytes.size() - table.offset ||
            table.link >= sections.size())
            throw std::runtime_error("Invalid ELF symbol table for WUGE code ranges");
        const auto& strings = sections[table.link];
        if (strings.offset > bytes.size() || strings.size > bytes.size() - strings.offset)
            throw std::runtime_error("Invalid ELF symbol strings for WUGE code ranges");
        for (std::uint64_t cursor = 0; cursor < table.size; cursor += table.entry_size) {
            const auto symbol_offset = table.offset + cursor;
            const auto info = static_cast<std::uint8_t>(Number(bytes, symbol_offset + 4, 1));
            const auto binding = static_cast<std::uint8_t>(info >> 4);
            const auto type = static_cast<std::uint8_t>(info & 0x0f);
            const auto section = static_cast<std::uint32_t>(Number(bytes, symbol_offset + 6, 2));
            // Local function symbols describe ordinary internal code, while
            // hidden/protected global function symbols can be absent from
            // .dynsym and are therefore otherwise invisible to the callback
            // registry. Include all ELF function bindings from .symtab; the
            // export-overlap pass below removes aliases already covered by
            // the dynamic symbol table. STT_NOTYPE remains local-only because
            // global NOTYPE entries also describe linker labels and data.
            if ((binding != kLocalBinding && binding != kGlobalBinding &&
                    binding != kWeakBinding) ||
                section == 0 || section >= sections.size() ||
                (type != kFunction && (type != kNoType || binding != kLocalBinding)) ||
                !(sections[section].flags & 4))
                continue;
            const auto address = Number(bytes, symbol_offset + 8, 8);
            const auto size = Number(bytes, symbol_offset + 16, 8);
            const auto& code = sections[section];
            if (address < code.address || address - code.address >= code.size ||
                size > code.size - (address - code.address))
                continue;
            symbols.push_back({section, address, size, binding, type});
        }
    }
    std::ranges::sort(symbols, [](const Symbol& left, const Symbol& right) {
        return std::tie(left.section, left.address, left.type, left.size) <
            std::tie(right.section, right.address, right.type, right.size);
    });

    std::vector<std::pair<std::uint64_t, std::uint64_t>> function_ranges;
    for (const auto& symbol : symbols) {
        if (symbol.type == kFunction && symbol.size)
            function_ranges.emplace_back(symbol.address, symbol.address + symbol.size);
    }
    const auto covered = [](const auto& ranges, std::uint64_t address) {
        return std::ranges::any_of(ranges, [address](const auto& range) {
            return address >= range.first && address < range.second;
        });
    };
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    for (size_t index = 0; index < symbols.size(); ++index) {
        const auto& symbol = symbols[index];
        if (symbol.type == kFunction && symbol.size) {
            const auto end = symbol.address + symbol.size;
            const bool overlaps_other_function = std::ranges::any_of(
                function_ranges, [&](const auto& range) {
                    return range.first != symbol.address &&
                        range.first < end && symbol.address < range.second;
                });
            if (!overlaps_other_function)
                ranges.emplace_back(symbol.address, end);
            continue;
        }
        if (symbol.type != kNoType || covered(function_ranges, symbol.address))
            continue;
        size_t next = index + 1;
        while (next < symbols.size() && symbols[next].section == symbol.section &&
               symbols[next].address <= symbol.address)
            ++next;
        if (next == symbols.size() || symbols[next].section != symbol.section ||
            symbols[next].address <= symbol.address)
            continue;
        ranges.emplace_back(symbol.address, symbols[next].address);
    }
    bool found_plt_sections = false;
    if (!section_names.empty()) {
        for (const auto& section : sections) {
            if (section.type != 1 || !(section.flags & 4) || !section.size ||
                section.address > UINT64_MAX - section.size)
                continue;
            const auto name = Text(section_names, section.name_offset);
            if (name == ".plt" || name == ".plt.sec" || name == ".plt.got" ||
                name == ".iplt") {
                ranges.emplace_back(section.address, section.address + section.size);
                found_plt_sections = true;
            }
        }
    }
    // Symbol tables are commonly stripped from production AOSP and APK
    // shared objects. Their .eh_frame FDEs still describe function extents,
    // so use validated unwind ranges as an additional source of static guest
    // entrypoints. The parser accepts only supported encodings and only FDEs
    // fully contained in executable sections; malformed or indirect records
    // never expand the executable admission surface.
    std::vector<detail::ElfExecutableRange> executable_sections;
    for (const auto& section : sections) {
        if (!(section.flags & 4) || !section.size ||
            section.address > UINT64_MAX - section.size)
            continue;
        executable_sections.push_back({section.address, section.address + section.size});
    }
    bool found_fde_ranges = false;
    if (!section_names.empty()) {
        for (const auto& section : sections) {
            if (section.type != 1 || Text(section_names, section.name_offset) != ".eh_frame" ||
                !section.size || section.offset > bytes.size() ||
                section.size > bytes.size() - section.offset)
                continue;
            const auto fde_ranges = detail::ReadEhFrameFunctionRanges(
                Slice(bytes, section.offset, section.size), section.address,
                executable_sections);
            found_fde_ranges = found_fde_ranges || !fde_ranges.empty();
            ranges.insert(ranges.end(), fde_ranges.begin(), fde_ranges.end());
        }
    }
    if (!found_fde_ranges) {
        const auto fde_ranges = detail::ReadEhFrameFunctionRangesFromProgramHeaders(bytes);
        ranges.insert(ranges.end(), fde_ranges.begin(), fde_ranges.end());
    }
    if (!found_plt_sections) {
        const auto plt_ranges = detail::ReadPltFunctionRangesFromProgramHeaders(bytes);
        ranges.insert(ranges.end(), plt_ranges.begin(), plt_ranges.end());
    }

    std::ranges::sort(ranges);
    std::vector<LocalGuestCodeRange> result;
    for (const auto& range : ranges) {
        if (range.first >= range.second) continue;
        if (!result.empty() && range.first < result.back().address + result.back().size) {
            const auto end = (std::max)(result.back().address + result.back().size,
                                        range.second);
            result.back().size = end - result.back().address;
        } else {
            result.push_back({range.first, range.second - range.first});
        }
    }
    return result;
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

std::vector<detail::EhFrameCfiProgram> ReadMappedUnwindPrograms(
        const void* image_base, std::uint64_t allocation_size,
        const void* program_headers, std::uint16_t count) {
    if (!image_base || !allocation_size || !program_headers || !count || count > 4096)
        return {};
    try {
    constexpr std::size_t header_size = 64;
    constexpr std::size_t entry_size = 56;
    const auto* headers = static_cast<const char*>(program_headers);
    std::vector<char> table(count * entry_size);
    std::memcpy(table.data(), headers, table.size());
    const auto read = [&](std::size_t offset, std::size_t width) {
        return Number(table, offset, width);
    };
    std::uint64_t file_size = header_size;
    bool has_unwind_header = false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = index * entry_size;
        const auto type = read(offset, 4);
        const auto file_offset = read(offset + 8, 8);
        const auto file_bytes = read(offset + 32, 8);
        const auto memory_bytes = read(offset + 40, 8);
        if (file_bytes > memory_bytes || file_offset > UINT64_MAX - file_bytes)
            return {};
        if (type == 1 || type == 0x6474e550)
            file_size = (std::max)(file_size, file_offset + file_bytes);
        has_unwind_header = has_unwind_header || type == 0x6474e550;
    }
    if (!has_unwind_header) return {};
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = index * entry_size;
        if (read(offset, 4) != 0x6474e550) continue;
        const auto unwind_file_offset = read(offset + 8, 8);
        const auto unwind_address = read(offset + 16, 8);
        const auto unwind_size = read(offset + 32, 8);
        const bool file_backed = [&] {
            for (std::size_t load_index = 0; load_index < count; ++load_index) {
                const auto load_offset = load_index * entry_size;
                if (read(load_offset, 4) != 1) continue;
                const auto load_file_offset = read(load_offset + 8, 8);
                const auto load_address = read(load_offset + 16, 8);
                const auto load_size = read(load_offset + 32, 8);
                if (unwind_address >= load_address &&
                    unwind_address - load_address <= load_size &&
                    unwind_size <= load_size - (unwind_address - load_address) &&
                    unwind_file_offset == load_file_offset +
                        (unwind_address - load_address))
                    return true;
            }
            return false;
        }();
        if (!file_backed) return {};
    }
    constexpr std::uint64_t kMaximumReconstruction = 256ull * 1024 * 1024;
    if (file_size > kMaximumReconstruction || file_size > SIZE_MAX) return {};
    std::vector<char> file(static_cast<std::size_t>(file_size));
    const auto base = reinterpret_cast<std::uintptr_t>(image_base);
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = index * entry_size;
        const auto type = read(offset, 4);
        if (type != 1) continue;
        const auto file_offset = read(offset + 8, 8);
        const auto virtual_address = read(offset + 16, 8);
        const auto file_bytes = read(offset + 32, 8);
        if (!file_bytes) continue;
        if (virtual_address > UINTPTR_MAX - base ||
            file_bytes > UINTPTR_MAX - (base + static_cast<std::uintptr_t>(virtual_address)) ||
            file_offset > file.size() || file_bytes > file.size() - file_offset)
            return {};
        std::memcpy(file.data() + static_cast<std::size_t>(file_offset),
            reinterpret_cast<const void*>(base + static_cast<std::uintptr_t>(virtual_address)),
            static_cast<std::size_t>(file_bytes));
    }
    const auto phdr_offset = file.size();
    if (table.size() > kMaximumReconstruction - phdr_offset) return {};
    file.resize(phdr_offset + table.size());
    const auto write = [&](std::size_t offset, std::uint64_t value,
                           std::size_t width) {
        for (std::size_t index = 0; index < width; ++index)
            file[offset + index] = static_cast<char>(value >> (index * 8));
    };
    file[0] = '\x7f'; file[1] = 'E'; file[2] = 'L'; file[3] = 'F';
    file[4] = 2; file[5] = 1; file[6] = 1;
    write(16, 3, 2); // ET_DYN
    write(18, 62, 2); // EM_X86_64
    write(20, 1, 4);
    write(32, phdr_offset, 8);
    write(54, entry_size, 2);
    write(56, count, 2);
    std::memcpy(file.data() + phdr_offset, table.data(), table.size());
    auto programs = detail::ReadEhFrameCfiProgramsFromProgramHeaders(file);
    for (auto& program : programs) {
        const bool relative_to_executable_load = [&] {
            for (std::size_t index = 0; index < count; ++index) {
                const auto offset = index * entry_size;
                if (read(offset, 4) != 1 || !(read(offset + 4, 4) & 1)) continue;
                const auto address = read(offset + 16, 8);
                const auto size = read(offset + 40, 8);
                if (program.function_begin >= address &&
                    program.function_begin - address <= size &&
                    program.function_end >= program.function_begin &&
                    program.function_end - address <= size) return true;
            }
            return false;
        }();
        if (relative_to_executable_load) continue;
        if (program.function_begin < base ||
            program.function_begin - base >= allocation_size ||
            program.function_end < base ||
            program.function_end - base > allocation_size) return {};
        program.function_begin -= base;
        program.function_end -= base;
    }
    return programs;
    } catch (...) {
        return {};
    }
}

int RegisterUnwindPrograms(const void* image_base,
        std::span<const detail::EhFrameCfiProgram> source_programs) {
    try {
    std::vector<winand_guest_unwind_program> programs;
    programs.reserve(source_programs.size());
    const auto base = reinterpret_cast<std::uintptr_t>(image_base);
    for (const auto& source : source_programs) {
        if (source.function_begin > UINTPTR_MAX - base ||
            source.function_end > UINTPTR_MAX - base)
            return -1;
        programs.push_back({
            base + static_cast<std::uintptr_t>(source.function_begin),
            base + static_cast<std::uintptr_t>(source.function_end),
            source.code_alignment, source.data_alignment, source.return_register,
            source.cie_instructions.data(), source.cie_instructions.size(),
            source.fde_instructions.data(), source.fde_instructions.size(),
            static_cast<std::uint8_t>(source.has_personality_augmentation),
            static_cast<std::uint8_t>(source.has_lsda_encoding),
            static_cast<std::uint8_t>(source.has_fde_augmentation),
            static_cast<std::uint8_t>(source.has_signal_frame),
            static_cast<std::uint8_t>(source.has_legacy_eh_augmentation)});
    }
    return winand_register_image_unwind_programs(image_base, programs.data(),
        programs.size());
    } catch (...) {
        return -1;
    }
}

struct File {
    Bytes headers;
    Bytes bytes;
    std::vector<Segment> segments;
    std::vector<LocalGuestCodeRange> guest_code_ranges;
    std::vector<detail::EhFrameCfiProgram> unwind_programs;
    Bytes dynamic;
    std::uint64_t entry_point;
    std::uint64_t program_headers_address = UINT64_MAX;
    std::uint64_t program_header_offset;
    std::uint16_t program_header_entry_size;
    std::uint16_t program_header_count;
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
        entry_point = Number(bytes, 24, 8);
        const auto count = Number(bytes, 56, 2);
        program_header_offset = Number(bytes, 32, 8);
        program_header_entry_size = static_cast<std::uint16_t>(Number(bytes, 54, 2));
        program_header_count = static_cast<std::uint16_t>(count);
        if (!count || count > UINT16_MAX || program_header_entry_size != 56)
            throw std::runtime_error("Invalid ELF program header table");
        headers = Slice(bytes, program_header_offset, count * 56);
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
            } else if (type == 6) {
                if (program_headers_address != UINT64_MAX)
                    throw std::runtime_error("Duplicate ELF PT_PHDR segment");
                program_headers_address = Number(entry, 16, 8);
            }
        }
        if (program_headers_address == UINT64_MAX) {
            for (const auto& segment : segments) {
                if (program_header_offset >= segment.offset &&
                    program_header_offset - segment.offset <= segment.file_size &&
                    headers.size() <= segment.file_size - (program_header_offset - segment.offset)) {
                    program_headers_address = segment.address + program_header_offset - segment.offset;
                    break;
                }
            }
        }
        guest_code_ranges = ReadLocalGuestCodeRanges(bytes);
        try {
            unwind_programs = detail::ReadEhFrameCfiProgramsFromProgramHeaders(bytes);
        } catch (...) {
            unwind_programs.clear();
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

std::vector<std::string> Image::NeededLibraries(Bytes bytes) {
    return ReadNeededLibraries(File(bytes));
}

Image::Image(Bytes bytes, GuestExecutionAdmission admission,
             ResolveFunction resolve, LoadDependency load_dependency,
             std::string_view guest_path, ReportMissingImport report_missing,
             Initialization initialization, ResolveTls resolve_tls,
             std::span<const uint64_t> gs_sites, std::span<const uint64_t> syscall_sites,
             std::span<const uint64_t> fs_sites, SyscallEncoding syscall_encoding,
             std::span<const PreparedTlsPatch> prepared_tls,
             std::span<const FusedSyscallSite> fused_syscalls, bool syscall_direct,
             std::optional<std::uint64_t> preferred_base, SnapshotCapture* capture) :
    admission_(std::move(admission)), path_(guest_path) {
    if (!admission_.IsValid() || !admission_.MatchesExecutable(bytes))
        throw std::runtime_error("ELF executable admission is missing or does not match the mapped bytes");
    const bool profile = !report_missing && ProfileElf();
    const bool cache_imports = !profile || !DisableProfiledImportCache();
    const auto start_time = profile ? ::GetTickCount64() : 0;
    File file(bytes);
    const auto strings = file.At(file.Tag(5), file.Tag(10));
    for (const auto& dependency : ReadNeededLibraries(file)) {
        if (!load_dependency) {
            throw std::runtime_error("ELF dependency requires a loader: " + std::string(dependency));
        }
        load_dependency(dependency);
    }
    const auto dependencies_done = profile ? ::GetTickCount64() : 0;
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
    constexpr uint64_t thunk_stride = winand::guest::kGuestTlsThunkStride;
    const auto max_thunks = (limit - end) / thunk_stride;
    if (gs_sites.size() > max_thunks || fs_sites.size() > max_thunks - gs_sites.size() ||
        prepared_tls.size() > max_thunks - gs_sites.size() - fs_sites.size())
        throw std::runtime_error("Too many guest TLS sites");
    // TLS instructions remain immutable in the mapped guest image. Their
    // GuestThreadState thunks are emitted into the WUGE shadow during lazy
    // publication, where their continuation can target the shadow generation.
    const std::uint64_t tls_thunk_count = 0;
    if (fused_syscalls.size() > (limit - end - tls_thunk_count * thunk_stride) / 16)
        throw std::runtime_error("Too many fused guest syscall sites");
    constexpr size_t syscall_bridge_capacity = 256;
    const auto syscall_thunk_bytes = fused_syscalls.empty() ? 0 :
        fused_syscalls.size() * 16 + syscall_bridge_capacity;
    if (syscall_thunk_bytes > limit - end - tls_thunk_count * thunk_stride)
        throw std::runtime_error("Too many fused guest syscall sites");
    const auto allocation_size = end + RoundUp(tls_thunk_count * thunk_stride + syscall_thunk_bytes, page);
    // A preferred base is used by snapshot capture/restore: the caller has
    // reserved the canonical arena, so commit exactly there. Any other
    // result would bake wrong absolute pointers into the snapshot.
    memory_ = preferred_base
        ? VirtualAlloc(reinterpret_cast<void*>(static_cast<std::uintptr_t>(*preferred_base)),
                       static_cast<size_t>(allocation_size), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)
        : VirtualAlloc(nullptr, static_cast<size_t>(allocation_size),
                       MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (preferred_base && memory_ !=
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(*preferred_base))) {
        MEMORY_BASIC_INFORMATION mbi{};
        const auto state = ::VirtualQuery(
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(*preferred_base)),
            &mbi, sizeof(mbi)) ? mbi.State : 0;
        throw std::runtime_error(std::format(
            "Canonical guest image base is unavailable: base={:#x} size={:#x} "
            "got={:#x} state={:#x} error={}", *preferred_base, allocation_size,
            reinterpret_cast<std::uintptr_t>(memory_), state, ::GetLastError()));
    }
    if (!memory_)
        throw std::runtime_error("Cannot allocate ELF module memory");
    memory_size_ = allocation_size;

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
        std::vector<std::uintptr_t> resolved_imports(count);
        std::vector<unsigned char> resolved_import_state(count);
        std::vector<std::uintptr_t> host_function_imports;
        size_t import_resolution_calls = 0;
        size_t import_resolution_cache_hits = 0;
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
            std::uintptr_t address = 0;
            if (name == "__tls_get_addr") {
                address = reinterpret_cast<std::uintptr_t>(&__tls_get_addr);
            } else {
                if (profile) ++import_resolution_calls;
                if (cache_imports && resolved_import_state[index]) {
                    if (profile) ++import_resolution_cache_hits;
                    address = resolved_imports[index];
                } else {
                    address = reinterpret_cast<std::uintptr_t>(resolve ? resolve(name) : nullptr);
                    if (cache_imports) {
                        resolved_imports[index] = address;
                        resolved_import_state[index] = 1;
                    }
                }
            }
            // Record every resolved undefined import here. The libdl registry
            // admits only exact executable host addresses and rejects guest
            // ELF/JIT ranges, so STT_NOTYPE function imports are covered too
            // without accidentally treating imported data as callable.
            if (address)
                host_function_imports.push_back(address);
            if (!address && (kind >> 4) != 2)
                missing_symbols.insert(name);
            return address;
        };
        for (const auto& segment : file.segments) {
            if (segment.file_size)
                std::memcpy(base + segment.address, bytes.data() + segment.offset, static_cast<size_t>(segment.file_size));
        }
        if (file.entry_point && segment_at(file.entry_point, 1, 1) &&
            file.program_headers_address != UINT64_MAX &&
            segment_at(file.program_headers_address, file.headers.size(), 0)) {
            entry_point_ = base + file.entry_point;
            program_headers_ = base + file.program_headers_address;
            program_header_entry_size_ = file.program_header_entry_size;
            program_header_count_ = file.program_header_count;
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
            bool external_import = false;
            bool internal_symbol = false;
            std::uint64_t import_index = 0;
            if (info == 8 && segment_at(addend, 0, 0)) {
                relocated = reinterpret_cast<std::uintptr_t>(base + addend);
            } else if (kind == 1 || (kind == 6 && !addend)) {
                import_index = info >> 32;
                if (import_index && import_index < count) {
                    const auto symbol = symbols.subspan(
                        static_cast<size_t>(import_index) * 24, 24);
                    external_import = Number(symbol, 6, 2) == 0;
                    const auto section = Number(symbol, 6, 2);
                    internal_symbol = section != 0 && section != 0xfff1;
                }
                relocated = symbol_address(import_index) + addend;
            } else {
                throw std::runtime_error("Unsupported ELF relocation type " + std::to_string(kind));
            }
            if (external_import && relocated)
                host_function_imports.push_back(relocated);
            std::memcpy(base + address, &relocated, sizeof(relocated));
            if (capture && external_import)
                capture->fixups.push_back({address, SnapshotFixupKind::kHostFunction,
                                           static_cast<std::uint32_t>(import_index), addend});
            else if (capture && (info == 8 || internal_symbol))
                // Absolute pointer into own image, delta-applied at restore.
                capture->fixups.push_back({address, SnapshotFixupKind::kGuestPointer, 0, 0});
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
                if (capture)
                    capture->fixups.push_back({address, SnapshotFixupKind::kGuestPointer, 0, 0});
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
            if (capture && kind == dtpmod && definition)
                capture->fixups.push_back({address, SnapshotFixupKind::kTlsModule,
                                           static_cast<std::uint32_t>(definition->module), 0});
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
                if (capture) {
                    // PLT entries may target defined (internal) symbols too;
                    // those are guest pointers, not host imports. SHN_ABS
                    // values are base-independent and need no fixup.
                    const auto symbol = symbols.subspan(
                        static_cast<size_t>(index) * 24, 24);
                    const auto section = Number(symbol, 6, 2);
                    if (section == 0)
                        capture->fixups.push_back({address, SnapshotFixupKind::kHostFunction,
                                                   static_cast<std::uint32_t>(index), 0});
                    else if (section != 0xfff1)
                        capture->fixups.push_back({address, SnapshotFixupKind::kGuestPointer,
                                                   0, 0});
                }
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

        guest_code_ranges_.reserve(file.guest_code_ranges.size());
        for (const auto& range : file.guest_code_ranges) {
            const auto overlaps_export = std::ranges::any_of(functions_,
                [&](const Symbol& function) {
                    const auto begin = reinterpret_cast<std::uintptr_t>(function.address) -
                        reinterpret_cast<std::uintptr_t>(base);
                    return range.address < begin + function.size &&
                        begin < range.address + range.size;
                });
            if (!overlaps_export && segment_at(range.address, range.size, 1))
                guest_code_ranges_.emplace_back(base + range.address, range.size);
        }

        function_index_.Build(functions_, [](const Symbol& symbol) -> const std::string& { return symbol.name; });
        object_index_.Build(objects_, [](const Symbol& symbol) -> const std::string& { return symbol.name; });
        tls_index_.Build(tls_symbols_, [](const auto& symbol) -> const std::string& { return symbol.first; });

        // The import audit exposes symbol addresses for dependency lookup only.
        if (report_missing) return;
        const auto relocations_done = profile ? ::GetTickCount64() : 0;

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

        if (!prepared_tls.empty()) {
            if (page != 4096 || prepared_tls.size() != gs_sites.size() + fs_sites.size())
                throw std::runtime_error("Prepared TLS layout does not match ELF allocation");
            std::uint64_t previous_gs_end = 0;
            std::uint64_t previous_fs_end = 0;
            for (size_t i = 0; i < prepared_tls.size(); ++i) {
                const auto& patch = prepared_tls[i];
                const bool fs = i >= gs_sites.size();
                const auto address = fs ? fs_sites[i - gs_sites.size()] : gs_sites[i];
                const auto length = patch.expected_size;
                // `expected` is a fixed 15-byte x86 instruction buffer. Reject
                // malformed in-memory plans before constructing a span over it.
                if (length < 5 || length > patch.expected.size())
                    throw std::runtime_error("Invalid prepared guest TLS instruction length");
                const auto target = end + i * thunk_stride;
                const auto decoded = winand::guest::DecodeGuestCode(
                    std::span<const uint8_t>(patch.expected.data(), length), address);
                winand::guest::GuestInstructionSemantics semantics{};
                std::string semantic_error;
                const bool decoded_site_valid = decoded.size() == 1 &&
                    decoded.front().length == length;
                const bool semantic_valid = decoded_site_valid &&
                    winand::guest::ClassifyGuestInstruction(
                        decoded.front(), semantics, semantic_error) &&
                    semantics.kind == winand::guest::GuestInstructionKind::segment;
                const bool semantic_fs = semantic_valid &&
                    semantics.segment.uses_guest_fs_base;
                const bool semantic_segment_base = semantic_valid &&
                    decoded.front().is_segment_base_instruction;
                const auto operation_matches_group = [&] {
                    if (!semantic_segment_base) return true;
                    const auto operation = decoded.front().segment_base_operation;
                    return patch.fs
                        ? operation == winand::guest::GuestSegmentBaseOperation::read_fs ||
                          operation == winand::guest::GuestSegmentBaseOperation::write_fs
                        : operation == winand::guest::GuestSegmentBaseOperation::read_gs ||
                          operation == winand::guest::GuestSegmentBaseOperation::write_gs;
                }();
                winand::guest::GuestSegmentTranslation expected_patch;
                const bool valid_translation = semantic_valid && operation_matches_group &&
                    winand::guest::EmitGuestInstruction(decoded.front(), semantics,
                        address, target, 0, expected_patch, semantic_error) &&
                    patch.helper_offset == expected_patch.helper_fixup &&
                    patch.thunk_size == expected_patch.thunk.size() &&
                    expected_patch.replacement.size() == length &&
                    std::memcmp(patch.replacement.data(),
                                expected_patch.replacement.data(), length) == 0 &&
                    std::memcmp(patch.thunk.data(),
                                expected_patch.thunk.data(), patch.thunk_size) == 0;
                const bool replacement_branches_to_expected_thunk =
                    replacement_branches_to_thunk(patch, address, target, length);
                if (!semantic_valid || semantic_fs != fs ||
                    semantic_segment_base != patch.segment_base ||
                    patch.fs != fs || patch.address != address || patch.thunk_address != target ||
                    !replacement_branches_to_expected_thunk ||
                    !patch.api_lookup || !valid_translation ||
                    (!patch.segment_base && patch.expected[0] != (fs ? 0x64 : 0x65)) ||
                    patch.replacement_size != length || patch.thunk_size < 8 ||
                    patch.thunk_size > thunk_stride ||
                    !patch.api_lookup ||
                    patch.helper_offset > patch.thunk_size - sizeof(uintptr_t) ||
                    address < (fs ? previous_fs_end : previous_gs_end) ||
                    !segment_at(address, length, 1) ||
                    std::memcmp(base + address, patch.expected.data(), length) != 0 ||
                    std::memcmp(file.At(address, length).data(), patch.expected.data(), length) != 0)
                    throw std::runtime_error("Invalid prepared guest TLS patch in " + path_ +
                                             " at guest address " + std::to_string(address));
                (fs ? previous_fs_end : previous_gs_end) = address + length;
                uintptr_t placeholder = 1;
                std::memcpy(&placeholder, patch.thunk.data() + patch.helper_offset,
                            sizeof(placeholder));
                if (placeholder != 0)
                    throw std::runtime_error("Invalid prepared TLS helper placeholder");
                // Validate the prepared template, but do not install it into
                // the guest image. The shared WUGE translator emits the
                // owner-bound thunk into the immutable executable shadow.
            }
            // GS and FS plan records are each ordered by address. Merge the two
            // sequences to catch cross-plan overlaps without allocating or sorting.
            size_t gs = 0, fs = 0;
            while (gs < gs_sites.size() && fs < fs_sites.size()) {
                const auto& gs_patch = prepared_tls[gs];
                const auto& fs_patch = prepared_tls[gs_sites.size() + fs];
                const auto gs_end = gs_patch.address + gs_patch.expected_size;
                const auto fs_end = fs_patch.address + fs_patch.expected_size;
                if (gs_end <= fs_patch.address) ++gs;
                else if (fs_end <= gs_patch.address) ++fs;
                else
                    throw std::runtime_error("Overlapping prepared TLS patches");
            }
        }

        if (prepared_tls.empty() && (!gs_sites.empty() || !fs_sites.empty())) {
            const auto validate_sites = [&](std::span<const uint64_t> sites,
                                            winand::guest::SegmentRegister expected_segment,
                                            uint64_t first_thunk) {
                uint64_t previous_site_end = 0;
                for (size_t index = 0; index < sites.size(); ++index) {
                    const auto address = sites[index];
                    if (address < previous_site_end || !segment_at(address, 5, 1))
                        throw std::runtime_error("Invalid legacy ELF guest TLS site");
                    uint64_t available = 0;
                    for (const auto& segment : file.segments) {
                        if (address >= segment.address &&
                            address - segment.address < segment.file_size) {
                            available = (std::min)(uint64_t{15},
                                segment.file_size - (address - segment.address));
                            break;
                        }
                    }
                    if (available < 5)
                        throw std::runtime_error("Truncated legacy ELF guest TLS instruction");
                    const auto source = file.At(address, available);
                    std::array<uint8_t, 15> instruction_bytes{};
                    std::memcpy(instruction_bytes.data(), source.data(),
                                static_cast<size_t>(available));
                    winand::guest::DecodedInstruction decoded;
                    bool decoded_complete = false;
                    for (size_t length = 5; length <= available; ++length) {
                        try {
                            decoded = winand::guest::DecodeGuestInstruction(
                                std::span<const uint8_t>(instruction_bytes.data(), length), address);
                            decoded_complete = true;
                            break;
                        } catch (const winand::guest::DecodeError&) {
                        }
                    }
                    if (!decoded_complete || decoded.length < 5 ||
                        !segment_at(address, decoded.length, 1) ||
                        std::memcmp(base + address, source.data(), decoded.length) != 0)
                        throw std::runtime_error("Invalid decoded legacy ELF guest TLS site");

                    const bool segment_matches = decoded.is_segment_base_instruction
                        ? (expected_segment == winand::guest::SegmentRegister::fs
                            ? decoded.segment_base_operation ==
                                  winand::guest::GuestSegmentBaseOperation::read_fs ||
                              decoded.segment_base_operation ==
                                  winand::guest::GuestSegmentBaseOperation::write_fs
                            : decoded.segment_base_operation ==
                                  winand::guest::GuestSegmentBaseOperation::read_gs ||
                              decoded.segment_base_operation ==
                                  winand::guest::GuestSegmentBaseOperation::write_gs)
                        : decoded.segment_accesses.size() == 1 &&
                          decoded.segment_accesses.front().segment == expected_segment;
                    if (!segment_matches)
                        throw std::runtime_error("Legacy ELF guest TLS site has the wrong segment");

                    winand::guest::GuestInstructionSemantics semantics{};
                    std::string translation_error;
                    if (!winand::guest::ClassifyGuestInstruction(
                            decoded, semantics, translation_error) ||
                        semantics.kind != winand::guest::GuestInstructionKind::segment)
                        throw std::runtime_error("Unsupported legacy ELF guest TLS instruction: " +
                            (translation_error.empty() ? "not a segment instruction" :
                                                         translation_error));
                    const auto thunk_offset = first_thunk + index * thunk_stride;
                    if (thunk_offset > UINTPTR_MAX - reinterpret_cast<uintptr_t>(base))
                        throw std::runtime_error("Legacy ELF guest TLS thunk address overflows");
                    winand::guest::GuestSegmentTranslation translation;
                    if (!winand::guest::EmitGuestInstruction(decoded, semantics,
                            reinterpret_cast<uintptr_t>(base) + address,
                            reinterpret_cast<uintptr_t>(base) + thunk_offset, 0,
                            translation, translation_error) ||
                        translation.replacement.size() != decoded.length ||
                        translation.thunk.empty() || translation.thunk.size() > thunk_stride)
                        throw std::runtime_error("Cannot validate legacy ELF guest TLS instruction: " +
                                                 translation_error);
                    previous_site_end = address + decoded.length;
                }
            };
            validate_sites(gs_sites, winand::guest::SegmentRegister::gs, end);
            validate_sites(fs_sites, winand::guest::SegmentRegister::fs,
                end + gs_sites.size() * thunk_stride);
        }

        if (!syscall_sites.empty() || (!syscall_direct && !fused_syscalls.empty())) {
            static const GuestSyscallHandler handler;
            if (!handler.registration) throw std::runtime_error("Cannot install guest syscall handler");
        }
        syscall_traps_.reserve(syscall_sites.size() + (syscall_direct ? 0 : fused_syscalls.size()));
        const bool prepared = syscall_encoding == SyscallEncoding::prepared;
        const unsigned char instruction[] = {0x0f, static_cast<unsigned char>(prepared ? 0x0b : 0x05)};
        uint64_t previous_site_end = 0;
        const auto register_trap = [&](uintptr_t pc) {
            const std::lock_guard lock(syscall_traps_mutex);
            if (!syscall_traps.insert(pc).second)
                throw std::runtime_error("Duplicate guest syscall trap address");
            syscall_traps_.push_back(pc);
        };
        for (const auto address : syscall_sites) {
            if (address < previous_site_end || !segment_at(address, sizeof(instruction), 1) ||
                std::memcmp(base + address, instruction, sizeof(instruction)) != 0)
                throw std::runtime_error("Invalid inline guest syscall site");
            const auto original = file.At(address, sizeof(instruction));
            const auto decoded = winand::guest::DecodeGuestInstruction(
                {reinterpret_cast<const uint8_t*>(original.data()), original.size()}, address);
            if (decoded.length != sizeof(instruction) ||
                (prepared ? !decoded.is_ud2 : !decoded.is_syscall))
                throw std::runtime_error("Invalid decoded ELF guest syscall site");
            auto* site = reinterpret_cast<unsigned char*>(base + address);
            // Prepared images already contain UD2. Register the trap without
            // modifying their instruction bytes.
            if (!prepared) {
                const auto source_bytes = std::span<const uint8_t>(
                    reinterpret_cast<const uint8_t*>(original.data()),
                    original.size());
                const auto destination_bytes = std::span<uint8_t>(
                    reinterpret_cast<uint8_t*>(site), sizeof(instruction));
                if (!winand::guest::EmitGuestSyscallGatewayTrap(
                        source_bytes, destination_bytes))
                    throw std::runtime_error("Cannot emit guest syscall gateway trap");
            }
            if (capture) capture->trap_sites.push_back(address);
            register_trap(reinterpret_cast<uintptr_t>(site));
            previous_site_end = address + sizeof(instruction);
        }
        if (!fused_syscalls.empty()) {
            const auto syscall_area = end + tls_thunk_count * thunk_stride;
            if (syscall_direct) {
                const auto bridge_address = syscall_area + fused_syscalls.size() * 16;
                auto* bridge = reinterpret_cast<unsigned char*>(base + bridge_address);
                std::vector<unsigned char> code{0x9c}; // pushfq
                for (const unsigned char op : {0x50, 0x51, 0x52, 0x53, 0x55, 0x56, 0x57})
                    code.push_back(op); // rax, rcx, rdx, rbx, rbp, rsi, rdi
                for (const unsigned char op : {0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57}) {
                    code.push_back(0x41);
                    code.push_back(op); // r8 through r15
                }
                code.insert(code.end(), {0x49, 0x89, 0xe4, // r12 = saved frame
                                         0x48, 0x83, 0xe4, 0xf0, // align the host stack
                                         0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00, // shadow space plus XMM save area
                                         0x49, 0x89, 0xe5}); // r13 = aligned save area
                for (unsigned reg = 0; reg < 6; ++reg) {
                    const unsigned char modrm = static_cast<unsigned char>(0x44 + (reg << 3));
                    code.insert(code.end(), {0xf3, 0x0f, 0x7f, modrm, 0x24,
                                             static_cast<unsigned char>(0x20 + 16 * reg)});
                }
                code.insert(code.end(), {0x4c, 0x89, 0xe1, // rcx = saved frame
                                         0x48, 0xb8}); // mov rax, dispatcher
                if (capture)
                    capture->fixups.push_back({bridge_address + code.size(),
                                               SnapshotFixupKind::kDispatcher, 0, 0});
                const auto dispatcher = reinterpret_cast<uint64_t>(&DispatchDirectGuestSyscall);
                const auto* dispatcher_bytes = reinterpret_cast<const unsigned char*>(&dispatcher);
                code.insert(code.end(), dispatcher_bytes, dispatcher_bytes + sizeof(dispatcher));
                code.insert(code.end(), {0xff, 0xd0, // call rax
                                         0x4c, 0x89, 0xec}); // rsp = aligned save area
                for (unsigned reg = 0; reg < 6; ++reg) {
                    const unsigned char modrm = static_cast<unsigned char>(0x44 + (reg << 3));
                    code.insert(code.end(), {0xf3, 0x0f, 0x6f, modrm, 0x24,
                                             static_cast<unsigned char>(0x20 + 16 * reg)});
                }
                code.insert(code.end(), {0x4c, 0x89, 0xe4, // restore the saved-frame stack
                                         0x48, 0x89, 0x44, 0x24, 0x70}); // saved rax = result
                for (int reg = 7; reg >= 0; --reg) {
                    code.push_back(0x41);
                    code.push_back(static_cast<unsigned char>(0x58 + reg)); // r15 down to r8
                }
                code.insert(code.end(), {0x5f, 0x5e, 0x5d, 0x5b, 0x5a, 0x59, 0x58, 0x9d, 0xc3});
                if (code.size() > syscall_bridge_capacity)
                    throw std::runtime_error("Guest syscall bridge exceeds reserved storage");
                std::memcpy(bridge, code.data(), code.size());

                uint64_t previous_fused_end = 0;
                for (size_t i = 0; i < fused_syscalls.size(); ++i) {
                    const auto& fused = fused_syscalls[i];
                    if (fused.address < previous_fused_end || !segment_at(fused.address, 7, 1))
                        throw std::runtime_error("Invalid or overlapping fused guest syscall site");
                    const auto source = file.At(fused.address, 7);
                    const auto* original = reinterpret_cast<const unsigned char*>(source.data());
                    uint32_t number{};
                    std::memcpy(&number, original + 1, sizeof(number));
                    const unsigned char expected_syscall = prepared ? 0x0b : 0x05;
                    if (original[0] != 0xb8 || number != fused.number || original[5] != 0x0f ||
                        original[6] != expected_syscall || std::memcmp(base + fused.address, original, 7))
                        throw std::runtime_error("Fused guest syscall does not match the verified ELF");

                    const auto stub_address = syscall_area + i * 16;
                    auto* stub = reinterpret_cast<unsigned char*>(base + stub_address);
                    stub[0] = 0xb8;
                    std::memcpy(stub + 1, &fused.number, sizeof(fused.number));
                    const auto patch = BuildGuestSyscallCallPatch(fused.address, stub_address);
                    std::memcpy(base + fused.address, patch.data(), patch.size());
                    stub[5] = 0xe9;
                    const auto jump_from = stub_address + 5;
                    const auto displacement = bridge_address - (jump_from + 5);
                    if (displacement > INT32_MAX)
                        throw std::runtime_error("Guest syscall bridge is outside rel32 range");
                    const auto relative = static_cast<uint32_t>(displacement);
                    std::memcpy(stub + 6, &relative, sizeof(relative));
                    RegisterThunkRange(fused.address + 5, stub_address, 16, capture);
                    previous_fused_end = fused.address + 7;
                }
            } else {
                uint64_t previous_fused_end = 0;
                for (const auto& fused : fused_syscalls) {
                    if (fused.address < previous_fused_end || !segment_at(fused.address, 7, 1))
                        throw std::runtime_error("Invalid or overlapping fused guest syscall site");
                    const auto source = file.At(fused.address, 7);
                    const auto* original = reinterpret_cast<const unsigned char*>(source.data());
                    uint32_t number{};
                    std::memcpy(&number, original + 1, sizeof(number));
                    const unsigned char expected_syscall = prepared ? 0x0b : 0x05;
                    if (original[0] != 0xb8 || number != fused.number || original[5] != 0x0f ||
                        original[6] != expected_syscall || std::memcmp(base + fused.address, original, 7))
                        throw std::runtime_error("Fused guest syscall does not match the verified ELF");
                    if (!prepared) {
                        const auto source_syscall = std::span<const uint8_t>(
                            reinterpret_cast<const uint8_t*>(original + 5), 2);
                        const auto destination_syscall = std::span<uint8_t>(
                            reinterpret_cast<uint8_t*>(base + fused.address + 5), 2);
                        if (!winand::guest::EmitGuestSyscallGatewayTrap(
                                source_syscall, destination_syscall))
                            throw std::runtime_error("Cannot emit fused guest syscall gateway trap");
                    }
                    if (capture) capture->trap_sites.push_back(fused.address + 5);
                    register_trap(reinterpret_cast<uintptr_t>(base + fused.address + 5));
                    previous_fused_end = fused.address + 7;
                }
            }
        }
        const auto translation_done = profile ? ::GetTickCount64() : 0;

        DWORD previous = 0;
        if (allocation_size != end &&
            !VirtualProtect(base + end, static_cast<size_t>(allocation_size - end),
                            PAGE_EXECUTE_READ, &previous))
            throw std::runtime_error("Cannot protect guest TLS thunks");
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
            if (segment.file_size) {
                const auto mapped_start = reinterpret_cast<std::uintptr_t>(base + start);
                const auto backed_length = RoundUp(segment.address + segment.file_size, page) - start;
                regions.push_back({mapped_start, mapped_start + backed_length,
                    segment.offset / page * page});
            }
        }
        if (!FlushInstructionCache(GetCurrentProcess(), memory_, static_cast<size_t>(allocation_size)))
            throw std::runtime_error("Cannot flush ELF instruction cache");
        if (!regions.empty()) {
            const std::string path(guest_path);
            if (winand_register_image(memory_, path.c_str(), regions.data(), regions.size()) != 0)
                throw std::runtime_error("Cannot register ELF load segments");
            registered_ = true;
            if (RegisterUnwindPrograms(memory_, file.unwind_programs) != 0) {
                std::fprintf(stderr,
                    "[WinAnd ELF] static unwind metadata was unavailable for %s\n",
                    path.c_str());
                std::fflush(stderr);
            }
        }
        if (winand_register_phdrs(memory_, path_.c_str(), file.headers.data(),
                static_cast<uint16_t>(file.headers.size() / 56), tls_module_, FindFunction("__cfi_check")) != 0)
            throw std::runtime_error("Cannot register ELF program headers");
        phdrs_registered_ = true;
        std::ranges::sort(host_function_imports);
        host_function_imports.erase(std::unique(host_function_imports.begin(),
            host_function_imports.end()), host_function_imports.end());
        for (const auto address : host_function_imports) {
            if (winand_register_guest_host_function(memory_,
                    reinterpret_cast<const void*>(address)) < 0)
                throw std::runtime_error("Cannot register resolved native ELF import");
        }
        std::vector<winand_guest_image_function> guest_functions;
        guest_functions.reserve(functions_.size() + guest_code_ranges_.size());
        for (const auto& symbol : functions_) {
            if (!symbol.size) continue;
            guest_functions.push_back({symbol.address,
                static_cast<size_t>(symbol.size),
                &winand::guest::PrepareStaticGuestFunction,
                &winand::guest::DispatchStaticGuestCallback});
        }
        for (const auto& [address, size] : guest_code_ranges_) {
            guest_functions.push_back({address, static_cast<size_t>(size),
                &winand::guest::PrepareStaticGuestFunction,
                &winand::guest::DispatchStaticGuestCallback});
        }
        if (!guest_functions.empty() && winand_register_guest_image_functions(
                memory_, guest_functions.data(), guest_functions.size()) != 0)
            throw std::runtime_error(std::format(
                "Cannot batch-register {} WUGE ELF code ranges",
                guest_functions.size()));
        if (profile) {
            const auto done = ::GetTickCount64();
            std::fprintf(stderr, "[WinAnd ELF] %s: deps(inclusive)=%llu ms, map+reloc=%llu ms, "
                "translate=%llu ms, protect+register=%llu ms, GS=%zu, FS=%zu, syscalls=%zu, "
                "initializers=%zu, import_resolutions=%zu, import_cache_hits=%zu, import_cache=%s\n",
                path_.c_str(), static_cast<unsigned long long>(dependencies_done - start_time),
                static_cast<unsigned long long>(relocations_done - dependencies_done),
                static_cast<unsigned long long>(translation_done - relocations_done),
                static_cast<unsigned long long>(done - translation_done),
                gs_sites.size(), fs_sites.size(), syscall_sites.size(), initializers.size(),
                import_resolution_calls, import_resolution_cache_hits,
                cache_imports ? "enabled" : "disabled");
            std::fflush(stderr);
        }
        initializers_ = std::move(initializers);
        if (capture) {
            capture->admission = admission_;
            capture->capture_base = reinterpret_cast<std::uintptr_t>(base);
            capture->allocation_size = allocation_size;
            for (const auto& segment : file.segments) {
                if (!segment.memory_size) continue;
                const DWORD protection = (segment.flags & 1) ? PAGE_EXECUTE_READ :
                                     (segment.flags & 2) ? PAGE_READWRITE : PAGE_READONLY;
                capture->segments.push_back({segment.address, segment.memory_size,
                                             segment.file_size, segment.offset, protection});
                const size_t bytes_begin = capture->segment_bytes.size();
                capture->segment_bytes.resize(bytes_begin +
                    static_cast<size_t>(segment.memory_size));
                std::memcpy(capture->segment_bytes.data() + bytes_begin,
                            base + segment.address,
                            static_cast<size_t>(segment.memory_size));
            }
            // Thunk/bridge area beyond the ELF segments is also executable
            // state created by patching; snapshot it as a trailing segment.
            if (allocation_size > end) {
                capture->segments.push_back({end, allocation_size - end, 0, 0,
                                             PAGE_EXECUTE_READ});
                const size_t bytes_begin = capture->segment_bytes.size();
                capture->segment_bytes.resize(bytes_begin +
                    static_cast<size_t>(allocation_size - end));
                std::memcpy(capture->segment_bytes.data() + bytes_begin,
                            base + end, static_cast<size_t>(allocation_size - end));
            }
            for (const auto& symbol : functions_)
                capture->functions.push_back({symbol.name,
                    reinterpret_cast<std::uintptr_t>(symbol.address) -
                        reinterpret_cast<std::uintptr_t>(base), symbol.size});
            for (const auto& [address, size] : guest_code_ranges_)
                capture->guest_code_ranges.push_back({
                    reinterpret_cast<std::uintptr_t>(address) -
                        reinterpret_cast<std::uintptr_t>(base), size});
            for (const auto& symbol : objects_)
                capture->objects.push_back({symbol.name,
                    reinterpret_cast<std::uintptr_t>(symbol.address) -
                        reinterpret_cast<std::uintptr_t>(base), symbol.size});
            capture->tls_symbols = tls_symbols_;
            for (const auto entry : initializers_)
                capture->initializers.push_back(entry -
                    reinterpret_cast<std::uintptr_t>(base));
            capture->entry_point_offset = entry_point_
                ? static_cast<std::uint64_t>(
                      reinterpret_cast<std::uintptr_t>(entry_point_) -
                      reinterpret_cast<std::uintptr_t>(base))
                : UINT64_MAX;
            // Record the phdr table independently of the entry-point
            // condition: restore must register phdrs for CFI owner lookup
            // exactly as pristine loading does (unconditionally).
            capture->program_headers_offset =
                file.program_headers_address != UINT64_MAX &&
                    segment_at(file.program_headers_address, file.headers.size(), 0)
                ? file.program_headers_address
                : UINT64_MAX;
            capture->program_header_entry_size = file.program_header_entry_size;
            capture->program_header_count = file.program_header_count;
            capture->tls_size = tls_size_;
            capture->tls_module_id = tls_module_;
            if (file.tls) {
                capture->tls_initialized_size = file.tls->initialized;
                capture->tls_alignment = file.tls->alignment;
                capture->tls_segment_address = file.tls->address;
            }
            capture->import_names.assign(count, {});
            for (std::uint64_t index = 1; index < count; ++index) {
                const auto symbol = symbols.subspan(
                    static_cast<size_t>(index) * 24, 24);
                if (Number(symbol, 6, 2) == 0)
                    capture->import_names[static_cast<size_t>(index)] =
                        std::string(Text(strings, Number(symbol, 0, 4)));
            }
        }
        if (initialization == Initialization::immediate) Initialize();
    } catch (...) {
        Release();
        throw;
    }
}

Image::Image(std::string_view guest_path, const SnapshotCapture& snapshot,
             const std::array<unsigned char, 32>& original_sha256,
             std::uint64_t restore_base, ResolveFunction resolve,
             ResolveTls resolve_tls, Initialization initialization,
             bool syscall_direct,
             std::uint64_t recorded_tls_module, std::int64_t& tls_delta,
             ReportMissingImport report_missing, std::uint64_t preassigned_tls_module,
             bool flush_immediate) :
    admission_(snapshot.admission), path_(guest_path) {
    if (!admission_.MatchesSourceDigest(original_sha256))
        throw std::runtime_error("Framework snapshot WUGE admission does not match its original ELF digest");
    (void)resolve_tls;
    (void)report_missing;
    (void)syscall_direct;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const std::uint64_t page = system.dwPageSize;
    const bool phases = ProfileElfPhases();
    const auto phase_t0 = phases ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto phase_stamp = [&]() {
        return phases ? std::chrono::steady_clock::now() : phase_t0;
    };
    const auto phase_us = [&](std::chrono::steady_clock::time_point since) {
        return phases ? static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - since).count()) : 0;
    };
    RestorePhaseTotals image_totals{};
    std::size_t protection_run_count = 0;
    std::size_t unwind_fde_count = 0;
    // The arena is normally pre-reserved by the caller (commit only); when
    // restoring without a reservation, reserve+commit the exact range.
    memory_ = VirtualAlloc(
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(restore_base)),
        static_cast<size_t>(snapshot.allocation_size), MEM_COMMIT, PAGE_READWRITE);
    if (!memory_)
        memory_ = VirtualAlloc(
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(restore_base)),
            static_cast<size_t>(snapshot.allocation_size),
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory_ ||
        memory_ != reinterpret_cast<void*>(static_cast<std::uintptr_t>(restore_base)))
        throw std::runtime_error("Canonical guest arena base is unavailable");
    memory_size_ = snapshot.allocation_size;
    auto phase_mark = phase_t0;
    if (phases) image_totals.alloc_us += phase_us(phase_mark);
    try {
        auto* base = static_cast<char*>(memory_);
        size_t cursor = 0;
        std::vector<winand_image_segment> regions;
        for (const auto& segment : snapshot.segments) {
            if (segment.memory_size > snapshot.segment_bytes.size() - cursor)
                throw std::runtime_error("Snapshot segment exceeds payload");
            std::memcpy(base + segment.address,
                        snapshot.segment_bytes.data() + cursor,
                        static_cast<size_t>(segment.memory_size));
            cursor += static_cast<size_t>(segment.memory_size);
            const auto start = segment.address / page * page;
            const auto length = RoundUp(segment.address + segment.memory_size, page) - start;
            load_ranges_.emplace_back(start, length);
            if (segment.file_size) {
                const auto mapped_start =
                    reinterpret_cast<std::uintptr_t>(base + start);
                const auto backed_length =
                    RoundUp(segment.address + segment.file_size, page) - start;
                regions.push_back({mapped_start, mapped_start + backed_length,
                    segment.file_offset / page * page});
            }
        }
        if (cursor != snapshot.segment_bytes.size())
            throw std::runtime_error("Snapshot payload size mismatch");
        if (phases) { image_totals.copy_us += phase_us(phase_mark); phase_mark = phase_stamp(); }

        // Register TLS before applying fixups so the bundle-uniform TLS
        // delta is known: the first TLS-bearing image restored from a
        // bundle derives it (live - recorded); later images reuse it.
        if (snapshot.tls_size) {
            // Eager restore pre-registers TLS serially (to preserve capture
            // order) and constructs images in parallel; the ID is handed in.
            tls_module_ = preassigned_tls_module
                ? preassigned_tls_module
                : winand_tls_register(
                    snapshot.tls_initialized_size
                        ? base + snapshot.tls_segment_address : nullptr,
                    snapshot.tls_initialized_size, snapshot.tls_size,
                    snapshot.tls_alignment);
            if (!tls_module_)
                throw std::runtime_error("Cannot register ELF TLS module");
            const auto recorded = recorded_tls_module
                ? recorded_tls_module : snapshot.tls_module_id;
            if (!recorded)
                throw std::runtime_error("Snapshot TLS module expectation mismatch");
            const auto live = static_cast<std::int64_t>(tls_module_);
            if (tls_delta == INT64_MIN)
                tls_delta = live - static_cast<std::int64_t>(recorded);
            if (live != static_cast<std::int64_t>(recorded) + tls_delta)
                throw std::runtime_error("Restored TLS module ID mismatch");
            tls_size_ = snapshot.tls_size;
        } else if (recorded_tls_module && !snapshot.tls_module_id) {
            throw std::runtime_error("Snapshot TLS module expectation mismatch");
        }
        tls_symbols_ = snapshot.tls_symbols;

        const auto base_delta = static_cast<std::int64_t>(
            reinterpret_cast<std::uintptr_t>(base)) -
            static_cast<std::int64_t>(snapshot.capture_base);
        std::vector<std::uintptr_t> host_function_imports;
        host_function_imports.reserve(snapshot.fixups.size());
        for (const auto& fixup : snapshot.fixups) {
            switch (fixup.kind) {
            case SnapshotFixupKind::kHostFunction: {
                std::uintptr_t target = 0;
                const std::string_view name =
                    (fixup.aux < snapshot.import_names.size())
                        ? std::string_view{snapshot.import_names[fixup.aux]}
                        : std::string_view{};
                if (name == "__tls_get_addr")
                    target = reinterpret_cast<std::uintptr_t>(&__tls_get_addr);
                else if (!name.empty())
                    target = reinterpret_cast<std::uintptr_t>(resolve ? resolve(name) : nullptr);
                target += static_cast<std::uintptr_t>(fixup.extra);
                std::memcpy(base + fixup.offset, &target, sizeof(target));
                if (target) host_function_imports.push_back(target);
                break;
            }
            case SnapshotFixupKind::kTlsLookup: {
                const auto helper = reinterpret_cast<std::uintptr_t>(
                    &winand_guest_thread_state_current_ms_abi);
                std::memcpy(base + fixup.offset, &helper, sizeof(helper));
                break;
            }
            case SnapshotFixupKind::kDispatcher: {
                const auto dispatcher =
                    reinterpret_cast<std::uintptr_t>(&DispatchDirectGuestSyscall);
                std::memcpy(base + fixup.offset, &dispatcher, sizeof(dispatcher));
                break;
            }
            case SnapshotFixupKind::kGuestPointer: {
                std::uintptr_t value = 0;
                std::memcpy(&value, base + fixup.offset, sizeof(value));
                value = static_cast<std::uintptr_t>(
                    static_cast<std::int64_t>(value) + base_delta);
                std::memcpy(base + fixup.offset, &value, sizeof(value));
                break;
            }
            case SnapshotFixupKind::kTlsModule: {
                if (tls_delta == INT64_MIN)
                    throw std::runtime_error("TLS module delta is unknown at restore");
                const auto value = static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(fixup.aux) + tls_delta);
                std::memcpy(base + fixup.offset, &value, sizeof(value));
                break;
            }
            default:
                throw std::runtime_error("Unsupported ELF bundle fixup kind");
            }
        }

        if (phases) { image_totals.fixup_us += phase_us(phase_mark); phase_mark = phase_stamp(); }
        if (!snapshot.trap_sites.empty()) {
            static const GuestSyscallHandler handler;
            if (!handler.registration)
                throw std::runtime_error("Cannot install guest syscall handler");
        }
        for (const auto& thunk : snapshot.thunk_sites)
            RegisterThunkRange(thunk.site_offset, thunk.thunk_offset, thunk.thunk_size, nullptr);

        functions_.reserve(snapshot.functions.size());
        for (const auto& symbol : snapshot.functions)
            functions_.push_back({symbol.name,
                base + symbol.offset, symbol.size});
        guest_code_ranges_.reserve(snapshot.guest_code_ranges.size());
        for (const auto& range : snapshot.guest_code_ranges)
            guest_code_ranges_.emplace_back(base + range.offset, range.size);
        objects_.reserve(snapshot.objects.size());
        for (const auto& symbol : snapshot.objects)
            objects_.push_back({symbol.name,
                base + symbol.offset, symbol.size});
        function_index_.Build(functions_, [](const Symbol& symbol) -> const std::string& { return symbol.name; });
        object_index_.Build(objects_, [](const Symbol& symbol) -> const std::string& { return symbol.name; });
        tls_index_.Build(tls_symbols_, [](const auto& symbol) -> const std::string& { return symbol.first; });

        if (phases) { image_totals.symbols_us += phase_us(phase_mark); phase_mark = phase_stamp(); }
        if (snapshot.entry_point_offset != UINT64_MAX)
            entry_point_ = base + snapshot.entry_point_offset;
        if (snapshot.program_headers_offset != UINT64_MAX)
            program_headers_ = base + snapshot.program_headers_offset;
        program_header_entry_size_ = snapshot.program_header_entry_size;
        program_header_count_ = snapshot.program_header_count;

        DWORD previous = 0;
        // Coalesce segment protections into runs: one VirtualProtect per
        // contiguous same-protection range, NOACCESS for gaps (replacing
        // the previous whole-range NOACCESS + per-segment pass, ~10 kernel
        // transitions per image). The snapshot's trailing segment already
        // carries the thunk/bridge area protection. Overlapping
        // page-rounded ranges resolve last-wins, matching sequential
        // per-segment protects.
        {
            std::vector<detail::ElfPageProtectionRange> ranges;
            ranges.reserve(snapshot.segments.size());
            for (const auto& segment : snapshot.segments) {
                if (!segment.memory_size) continue;
                ranges.push_back({segment.address / page * page,
                    RoundUp(segment.address + segment.memory_size, page),
                    static_cast<std::uint32_t>(segment.protection)});
            }
            // Resolve final protections by segment boundaries rather than
            // allocating and scanning one DWORD for every page in the ELF
            // reservation. Large sparse images can reserve gigabytes while
            // containing only a handful of PT_LOAD segments.
            const auto total_end = RoundUp(snapshot.allocation_size, page);
            std::vector<detail::ElfPageProtectionRun> runs;
            if (!detail::BuildElfPageProtectionRuns(total_end, page, ranges,
                    PAGE_NOACCESS, runs))
                throw std::runtime_error("Cannot resolve ELF segment page protections");
            protection_run_count = runs.size();
            for (const auto& run : runs) {
                if (!VirtualProtect(base + run.begin,
                                    static_cast<size_t>(run.end - run.begin),
                                    static_cast<DWORD>(run.protection), &previous))
                    throw std::runtime_error("Cannot protect ELF load segment");
            }
        }
        if (phases) { image_totals.protect_us += phase_us(phase_mark); phase_mark = phase_stamp(); }
        if (flush_immediate &&
            !FlushInstructionCache(GetCurrentProcess(), memory_,
                                   static_cast<size_t>(snapshot.allocation_size)))
            throw std::runtime_error("Cannot flush ELF instruction cache");
        if (!regions.empty()) {
            const std::string path(guest_path);
            if (winand_register_image(memory_, path.c_str(), regions.data(),
                                      regions.size()) != 0)
                throw std::runtime_error("Cannot register ELF load segments");
            registered_ = true;
        }
        if (snapshot.program_headers_offset != UINT64_MAX) {
            if (snapshot.program_headers_offset > snapshot.allocation_size ||
                snapshot.program_header_count >
                    (snapshot.allocation_size - snapshot.program_headers_offset) / 56)
                throw std::runtime_error("Restored ELF program-header table is outside the image");
            const auto unwind_read_started = std::chrono::steady_clock::now();
            const auto unwind_programs = ReadMappedUnwindPrograms(memory_,
                snapshot.allocation_size, base + snapshot.program_headers_offset,
                snapshot.program_header_count);
            unwind_fde_count = unwind_programs.size();
            const auto unwind_read_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                    unwind_read_started).count();
            if (ProfileElfPhases()) {
                std::fprintf(stderr,
                    "[WinAnd ELF phases] %s: unwind-parse=%lld ms, FDEs=%zu\n",
                    path_.c_str(), static_cast<long long>(unwind_read_elapsed),
                    unwind_programs.size());
                std::fflush(stderr);
            }
            const auto unwind_register_started = std::chrono::steady_clock::now();
            if (RegisterUnwindPrograms(memory_, unwind_programs) != 0) {
                std::fprintf(stderr,
                    "[WinAnd ELF] restored static unwind metadata was unavailable for %s\n",
                    path_.c_str());
                std::fflush(stderr);
            }
            if (ProfileElfPhases()) {
                const auto elapsed = std::chrono::duration_cast<
                    std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                        unwind_register_started).count();
                std::fprintf(stderr,
                    "[WinAnd ELF phases] %s: unwind-register=%lld ms, FDEs=%zu\n",
                    path_.c_str(), static_cast<long long>(elapsed),
                    unwind_programs.size());
                std::fflush(stderr);
            }
            if (winand_register_phdrs(memory_, path_.c_str(),
                    base + snapshot.program_headers_offset,
                    snapshot.program_header_count, tls_module_,
                    FindFunction("__cfi_check")) != 0)
                throw std::runtime_error("Cannot register ELF program headers");
            phdrs_registered_ = true;
            std::ranges::sort(host_function_imports);
            host_function_imports.erase(std::unique(host_function_imports.begin(),
                host_function_imports.end()), host_function_imports.end());
            for (const auto address : host_function_imports) {
                if (winand_register_guest_host_function(memory_,
                        reinterpret_cast<const void*>(address)) < 0)
                    throw std::runtime_error("Cannot register restored native ELF import");
            }
            std::vector<winand_guest_image_function> guest_functions;
            guest_functions.reserve(functions_.size() + guest_code_ranges_.size());
            for (const auto& symbol : functions_) {
                if (!symbol.size) continue;
                guest_functions.push_back({symbol.address,
                    static_cast<size_t>(symbol.size),
                    &winand::guest::PrepareStaticGuestFunction,
                    &winand::guest::DispatchStaticGuestCallback});
            }
            for (const auto& [address, size] : guest_code_ranges_) {
                guest_functions.push_back({address, static_cast<size_t>(size),
                    &winand::guest::PrepareStaticGuestFunction,
                    &winand::guest::DispatchStaticGuestCallback});
            }
            if (!guest_functions.empty() && winand_register_guest_image_functions(
                    memory_, guest_functions.data(), guest_functions.size()) != 0)
                throw std::runtime_error(std::format(
                    "Cannot batch-register {} restored WUGE ELF code ranges",
                    guest_functions.size()));
        }
        // Register trap PCs only once the code is executable and flushed, so
        // a faulting trap site can never dispatch into unbound fixups.
        for (const auto site : snapshot.trap_sites) {
            const auto pc = reinterpret_cast<std::uintptr_t>(base + site);
            const std::lock_guard lock(syscall_traps_mutex);
            if (!syscall_traps.insert(pc).second)
                throw std::runtime_error("Duplicate guest syscall trap address");
            syscall_traps_.push_back(pc);
        }
        for (const auto offset : snapshot.initializers)
            initializers_.push_back(reinterpret_cast<std::uintptr_t>(base + offset));
        if (phases) {
            image_totals.register_us += phase_us(phase_mark);
            std::uint64_t completed_images = 0;
            {
                const std::lock_guard lock(PhaseTotalsMutex());
                auto& totals = PhaseTotals();
                totals.alloc_us += image_totals.alloc_us;
                totals.copy_us += image_totals.copy_us;
                totals.fixup_us += image_totals.fixup_us;
                totals.symbols_us += image_totals.symbols_us;
                totals.protect_us += image_totals.protect_us;
                totals.register_us += image_totals.register_us;
                totals.images += 1;
                completed_images = totals.images;
            }
            const auto total_us = phase_us(phase_t0);
            if (total_us >= 100'000) {
                std::fprintf(stderr,
                    "[WinAnd ELF phases] slow-image path=%s total=%lluus alloc=%lluus "
                    "copy=%lluus fixups=%lluus symbols=%lluus protect=%lluus "
                    "register=%lluus allocation=%llu segment-bytes=%zu segments=%zu "
                    "fixups-count=%zu functions=%zu guest-ranges=%zu FDEs=%zu "
                    "protection-runs=%zu\n",
                    path_.c_str(), static_cast<unsigned long long>(total_us),
                    static_cast<unsigned long long>(image_totals.alloc_us),
                    static_cast<unsigned long long>(image_totals.copy_us),
                    static_cast<unsigned long long>(image_totals.fixup_us),
                    static_cast<unsigned long long>(image_totals.symbols_us),
                    static_cast<unsigned long long>(image_totals.protect_us),
                    static_cast<unsigned long long>(image_totals.register_us),
                    static_cast<unsigned long long>(snapshot.allocation_size),
                    snapshot.segment_bytes.size(), snapshot.segments.size(),
                    snapshot.fixups.size(), snapshot.functions.size(),
                    snapshot.guest_code_ranges.size(), unwind_fde_count,
                    protection_run_count);
                std::fflush(stderr);
            }
            if (completed_images % 32 == 0) PrintPhaseTotalsIfRequested();
        }
        if (initialization == Initialization::immediate) Initialize();
    } catch (...) {
        Release();
        throw;
    }
}

void Image::Initialize() {
    if (!admission_.IsValid())
        throw std::runtime_error("Cannot run ELF initializers without WUGE execution admission");
    if (initializers_.empty()) return;
    std::vector<std::uintptr_t> entries;
    entries.swap(initializers_);
    const bool profile = ProfileElf();
    const auto init_start = profile ? ::GetTickCount64() : 0;
    if (profile) {
        std::fprintf(stderr, "[WinAnd ELF] %s: entering %zu initializers\n", path_.c_str(), entries.size());
        std::fflush(stderr);
    }
    const winand::GuestFsScope tls;
    const auto base = reinterpret_cast<uintptr_t>(memory_);
    for (const auto entry : entries) {
        InitializerFault fault{};
        const auto started = profile ? ::GetTickCount64() : 0;
        const bool success = run_initializer(reinterpret_cast<const void*>(entry), &fault);
        if (profile) {
            const auto elapsed = ::GetTickCount64() - started;
            if (!success || elapsed >= 50) {
                std::fprintf(stderr, "[WinAnd ELF] %s initializer +0x%llx: %llu ms%s\n",
                    path_.c_str(), static_cast<unsigned long long>(entry - base),
                    static_cast<unsigned long long>(elapsed), success ? "" : " (fault)");
                std::fflush(stderr);
            }
        }
        if (success) continue;
        AddressInfo location{};
        const auto pc = DescribeAddress(reinterpret_cast<void*>(fault.instruction), location)
            ? std::format("image+{:#x}", fault.instruction - base)
            : std::format("{:#x}", fault.instruction);
        uintptr_t guest_pc = 0;
        uint64_t source_object_id = 0;
        uint64_t source_backing_offset = 0;
        uint64_t source_generation = 0;
        uintptr_t translated_offset = 0;
        const bool has_guest_pc = winand_guest_shadow_location_for_pc(
            fault.instruction, &guest_pc, &source_object_id,
            &source_backing_offset, &source_generation, &translated_offset);
        std::string instruction_bytes;
        for (SIZE_T index = 0; index < fault.instruction_bytes_read; ++index) {
            if (!instruction_bytes.empty()) instruction_bytes.push_back(' ');
            instruction_bytes += std::format("{:02x}", fault.instruction_bytes[index]);
        }
        const auto& cpu = fault.context;
        throw std::runtime_error(std::format(
            "ELF initializer in {} at image+{:#x} faulted ({:#010x}, PC {}, "
            "guest PC {}, source object {}, backing offset {:#x}, generation {}, "
            "translated offset {:#x}, accessed {:#x}, access kind {}, bytes [{}], "
            "RAX={:#x} RBX={:#x} RCX={:#x} RDX={:#x} RSI={:#x} RDI={:#x} "
            "RBP={:#x} RSP={:#x} R8={:#x} R9={:#x} R10={:#x} R11={:#x} "
            "R12={:#x} R13={:#x} R14={:#x} R15={:#x} EFLAGS={:#x})",
            path_, entry - base, fault.code, pc,
            has_guest_pc ? std::format("{:#x}", guest_pc) : std::string("unmapped"),
            has_guest_pc ? source_object_id : 0,
            has_guest_pc ? source_backing_offset : 0,
            has_guest_pc ? source_generation : 0,
            has_guest_pc ? translated_offset : 0, fault.accessed, fault.access_kind,
            instruction_bytes, cpu.Rax, cpu.Rbx, cpu.Rcx, cpu.Rdx, cpu.Rsi, cpu.Rdi,
            cpu.Rbp, cpu.Rsp, cpu.R8, cpu.R9, cpu.R10, cpu.R11, cpu.R12, cpu.R13,
            cpu.R14, cpu.R15, cpu.EFlags));
    }
    if (profile) {
        std::fprintf(stderr, "[WinAnd ELF] %s: initializers(total)=%llu ms\n", path_.c_str(),
            static_cast<unsigned long long>(::GetTickCount64() - init_start));
        std::fflush(stderr);
    }
}

void Image::PublishDebugMapping(std::string_view host_path) noexcept {
    if (debug_published_ || !memory_ || !::IsDebuggerPresent()) return;
    try {
        uint64_t size = 0;
        for (const auto& [start, length] : load_ranges_) size = (std::max)(size, start + length);
        const auto message = winand::debug_mapping::Load(reinterpret_cast<uintptr_t>(memory_), size, host_path);
        if (!message.empty()) { ::OutputDebugStringA(message.c_str()); debug_published_ = true; }
    } catch (...) {} // Debug announcements must never alter guest execution.
}

Image::~Image() {
    Release();
}

void Image::RegisterThunkRange(std::uint64_t site_offset, std::uint64_t thunk_offset,
                               std::uint64_t size, SnapshotCapture* capture) {
    const auto base = reinterpret_cast<std::uintptr_t>(memory_);
    const auto thunk_begin = base + static_cast<std::uintptr_t>(thunk_offset);
    const auto guest_pc = base + static_cast<std::uintptr_t>(site_offset);
    if (winand_register_guest_thunk_range(
            reinterpret_cast<void*>(thunk_begin), static_cast<size_t>(size), guest_pc) == 0)
        thunk_ranges_.emplace_back(thunk_begin, static_cast<size_t>(size));
    if (capture) capture->thunk_sites.push_back({site_offset, thunk_offset, size});
}

void Image::Release() noexcept {
    for (const auto& [begin, size] : thunk_ranges_)
        winand_unregister_guest_thunk_range(reinterpret_cast<void*>(begin), size);
    thunk_ranges_.clear();
    if (debug_published_) {
        try { if (::IsDebuggerPresent()) ::OutputDebugStringA(winand::debug_mapping::Unload(reinterpret_cast<uintptr_t>(memory_)).c_str()); }
        catch (...) {}
        debug_published_ = false;
    }
    if (!syscall_traps_.empty()) {
        const std::lock_guard lock(syscall_traps_mutex);
        for (const auto pc : syscall_traps_) syscall_traps.erase(pc);
    }
    if (phdrs_registered_) {
        winand_unregister_phdrs(memory_);
        phdrs_registered_ = false;
    }
    if (registered_) {
        winand_unregister_image(memory_);
        registered_ = false;
    }
    if (tls_module_) winand_tls_unregister(tls_module_);
    VirtualFree(memory_, 0, MEM_RELEASE);
    memory_ = nullptr;
    memory_size_ = 0;
}

void* Image::FindFunction(std::string_view name) const {
    const auto index = function_index_.Find(name);
    return index ? functions_[*index].address : nullptr;
}

void* Image::FindSymbol(std::string_view name) const {
    if (auto* function = FindFunction(name)) return function;
    const auto index = object_index_.Find(name);
    return index ? objects_[*index].address : nullptr;
}

std::optional<Image::TlsSymbol> Image::FindTlsSymbol(std::string_view name) const {
    const auto index = tls_index_.Find(name);
    if (!index) return std::nullopt;
    return TlsSymbol{tls_module_, tls_symbols_[*index].second, tls_size_};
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
