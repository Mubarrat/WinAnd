#include "native_preparation.h"

#include "encoding.h"
#include "package_file.h"
#include "winand/guest_syscall_fast_path.h"
#include "winand/guest_syscall_instruction.h"
#include "winand/guest_instruction_decoder.h"
#include "winand/guest_instruction_translation.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace winand::cli {
namespace {
namespace fs = std::filesystem;
using Bytes = std::span<const char>;

class Handle {
public:
    explicit Handle(HANDLE value) : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value_; }
private:
    HANDLE value_;
};

class TemporaryFile {
public:
    explicit TemporaryFile(const fs::path& directory) {
        wchar_t path[MAX_PATH]{};
        if (!GetTempFileNameW(directory.c_str(), L"WAP", 0, path))
            throw std::runtime_error("Cannot create native preparation temporary file");
        path_ = path;
    }
    ~TemporaryFile() {
        std::error_code ignored;
        fs::remove(path_, ignored);
    }
    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;
    const fs::path& path() const { return path_; }
private:
    fs::path path_;
};

std::array<unsigned char, 32> DigestBytes(Bytes bytes) {
    std::array<unsigned char, 32> hash{};
    if (bytes.size() > ULONG_MAX ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), hash.data(), static_cast<ULONG>(hash.size())) < 0)
        throw std::runtime_error("Cannot calculate SHA-256");
    return hash;
}

template<class T>
void AppendLittle(std::vector<char>& output, T value) {
    for (size_t i = 0; i < sizeof(T); ++i)
        output.push_back(static_cast<char>(static_cast<uint64_t>(value) >> (i * 8)));
}

void AppendHash(std::vector<char>& output, Bytes input) {
    const auto hash = DigestBytes(input);
    output.insert(output.end(), reinterpret_cast<const char*>(hash.data()),
                  reinterpret_cast<const char*>(hash.data() + hash.size()));
}

void Write(const fs::path& path, Bytes bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("Cannot write native preparation artifact");
}

std::wstring Quote(std::wstring_view arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(2 * slashes, L'\\');
    return out + L'"';
}

std::string Decode(const fs::path& decoder, std::span<const std::wstring> args) {
    const TemporaryFile output(fs::temp_directory_path());
    const TemporaryFile error(fs::temp_directory_path());
    bool succeeded = false;
    {
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        const Handle stdout_file(CreateFileW(output.path().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                             &attributes, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        const Handle stderr_file(CreateFileW(error.path().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                             &attributes, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        const Handle stdin_file(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                            &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (stdout_file.get() == INVALID_HANDLE_VALUE || stderr_file.get() == INVALID_HANDLE_VALUE ||
            stdin_file.get() == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Cannot redirect LLVM objdump");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = stdin_file.get();
        startup.hStdOutput = stdout_file.get();
        startup.hStdError = stderr_file.get();
        auto command = Quote(decoder.wstring());
        for (const auto& arg : args) command += L" " + Quote(arg);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(decoder.c_str(), command.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
            throw std::runtime_error("Cannot start LLVM objdump");
        const Handle process(info.hProcess), thread(info.hThread);
        if (WaitForSingleObject(process.get(), 120000) != WAIT_OBJECT_0) {
            TerminateProcess(process.get(), 1);
            WaitForSingleObject(process.get(), 5000);
            throw std::runtime_error("LLVM objdump did not exit within two minutes");
        }
        DWORD status{};
        succeeded = GetExitCodeProcess(process.get(), &status) && status == 0;
    }
    if (!succeeded) {
        const PackageFile diagnostics(error.path());
        const auto bytes = diagnostics.bytes();
        throw std::runtime_error(decoder.filename().string() + " failed: " +
                                 std::string(bytes.begin(), bytes.end()));
    }
    const PackageFile result(output.path());
    const auto bytes = result.bytes();
    return {bytes.begin(), bytes.end()};
}

ElfFunctionRanges read_elf_function_ranges_impl(std::wstring_view llvm_objdump,
                                                 const fs::path& elf) {
    const fs::path readobj = fs::path(llvm_objdump).parent_path() / L"llvm-readobj.exe";
    if (!fs::is_regular_file(readobj))
        throw std::runtime_error(
            "llvm-readobj.exe beside llvm-objdump is required for ELF function boundaries");
    const std::wstring args[]{L"--unwind", elf.wstring()};
    const auto output = Decode(readobj, args);
    ElfFunctionRanges ranges;
    std::optional<uint64_t> function_start;
    std::istringstream lines(output);
    for (std::string line; std::getline(lines, line);) {
        constexpr std::string_view start_key = "initial_location:";
        constexpr std::string_view range_key = "address_range:";
        if (const auto start_at = line.find(start_key); start_at != line.npos) {
            auto value = std::string_view(line).substr(start_at + start_key.size());
            const auto first = value.find_first_not_of(" \t");
            if (first == value.npos) {
                function_start.reset();
                continue;
            }
            value.remove_prefix(first);
            if (value.starts_with("0x") || value.starts_with("0X")) value.remove_prefix(2);
            uint64_t parsed{};
            const auto end = value.find_first_of(" \t)");
            const auto token_end = end == value.npos ? value.size() : end;
            const auto [parsed_end, error] = std::from_chars(
                value.data(), value.data() + token_end, parsed, 16);
            if (error != std::errc{} || parsed_end != value.data() + token_end)
                throw std::runtime_error("Invalid ELF unwind function start address");
            function_start = parsed;
            continue;
        }
        const auto range_at = line.find(range_key);
        if (!function_start || range_at == line.npos) continue;
        auto value = std::string_view(line).substr(range_at + range_key.size());
        const auto first = value.find_first_not_of(" \t");
        if (first == value.npos)
            throw std::runtime_error("Empty ELF unwind function range");
        value.remove_prefix(first);
        if (value.starts_with("0x") || value.starts_with("0X")) value.remove_prefix(2);
        const auto end = value.find_first_of(" \t)");
        const auto token_end = end == value.npos ? value.size() : end;
        uint64_t length{};
        const auto [parsed_end, error] = std::from_chars(
            value.data(), value.data() + token_end, length, 16);
        if (error != std::errc{} || parsed_end != value.data() + token_end)
            throw std::runtime_error("Invalid ELF unwind function length");
        if (length) {
            if (length > UINT64_MAX - *function_start)
                throw std::runtime_error("Invalid ELF unwind function range");
            ranges.emplace_back(*function_start, *function_start + length);
        }
        function_start.reset();
    }
    std::ranges::sort(ranges);
    if (ranges.empty()) {
        const std::wstring symbol_args[]{L"--symbols", elf.wstring()};
        const auto symbols = Decode(readobj, symbol_args);
        bool in_symbol = false;
        bool function = false;
        std::optional<uint64_t> value;
        std::optional<uint64_t> size;
        const auto append_symbol = [&] {
            if (in_symbol && function && value && size && *size && *size <= UINT64_MAX - *value)
                ranges.emplace_back(*value, *value + *size);
            in_symbol = false;
            function = false;
            value.reset();
            size.reset();
        };
        std::istringstream symbol_lines(symbols);
        for (std::string line; std::getline(symbol_lines, line);) {
            if (line.find("Symbol {") != line.npos) {
                append_symbol();
                in_symbol = true;
                continue;
            }
            if (!in_symbol) continue;
            if (line.find("Type: Function") != line.npos) {
                function = true;
                continue;
            }
            const auto parse_field = [&](std::string_view key, int base) -> std::optional<uint64_t> {
                const auto field = line.find(key);
                if (field == line.npos) return {};
                auto token = std::string_view(line).substr(field + key.size());
                const auto first = token.find_first_not_of(" \t");
                if (first == token.npos) return {};
                token.remove_prefix(first);
                if (token.starts_with("0x") || token.starts_with("0X")) token.remove_prefix(2);
                const auto end = token.find_first_of(" \t)");
                const auto count = end == token.npos ? token.size() : end;
                uint64_t parsed{};
                const auto [parsed_end, error] = std::from_chars(
                    token.data(), token.data() + count, parsed, base);
                if (error != std::errc{} || parsed_end != token.data() + count)
                    throw std::runtime_error("Invalid ELF function symbol field");
                return parsed;
            };
            if (auto parsed = parse_field("Value:", 16)) value = *parsed;
            if (auto parsed = parse_field("Size:", 10)) size = *parsed;
            if (line.find('}') != line.npos) append_symbol();
        }
        append_symbol();
        std::ranges::sort(ranges);
    }
    if (ranges.empty())
        throw std::runtime_error("ELF has no function ranges in unwind metadata or function symbols");
    return ranges;
}

bool is_address_in_elf_function_range_impl(const ElfFunctionRanges& ranges,
                                           uint64_t address) {
    const auto after = std::upper_bound(ranges.begin(), ranges.end(), address,
        [](uint64_t value, const auto& range) { return value < range.first; });
    return after != ranges.begin() && address < std::prev(after)->second;
}

fs::path ExecutableDirectory() {
    std::wstring executable(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!size || size >= executable.size())
        throw std::runtime_error("Cannot locate the native preparation tools");
    executable.resize(size);
    return fs::path(executable).parent_path();
}

fs::path FindDecoder(const std::string& name) {
    const auto path = utf16(name);
    if (fs::path(path).has_parent_path()) return fs::absolute(path);
    if (name == "llvm-objdump") {
        const auto bundled = ExecutableDirectory() / L"llvm-objdump.exe";
        if (fs::is_regular_file(bundled)) return bundled;
    }
    const DWORD size = SearchPathW(nullptr, path.c_str(), L".exe", 0, nullptr, nullptr);
    if (!size) throw std::runtime_error("Cannot find LLVM objdump");
    std::wstring result(size, L'\0');
    const DWORD length = SearchPathW(nullptr, path.c_str(), L".exe", size, result.data(), nullptr);
    if (!length || length >= size) throw std::runtime_error("Cannot resolve LLVM objdump path");
    result.resize(length);
    return result;
}

uint64_t Number(Bytes bytes, size_t offset, unsigned size) {
    if (offset > bytes.size() || size > bytes.size() - offset)
        throw std::runtime_error("Truncated ELF header");
    uint64_t result = 0;
    for (unsigned i = 0; i < size; ++i)
        result |= static_cast<uint64_t>(static_cast<unsigned char>(bytes[offset + i])) << (i * 8);
    return result;
}

struct Segment { uint64_t address, offset, size; };

std::vector<Segment> ExecutableSegments(Bytes image) {
    const auto offset = Number(image, 32, 8);
    const auto count = Number(image, 56, 2);
    if (Number(image, 54, 2) != 56 || offset > image.size() || count > (image.size() - offset) / 56)
        throw std::runtime_error("Invalid ELF program headers");
    std::vector<Segment> segments;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = static_cast<size_t>(offset) + i * 56;
        if (Number(image, at, 4) != 1 || !(Number(image, at + 4, 4) & 1)) continue;
        const Segment segment{Number(image, at + 16, 8), Number(image, at + 8, 8), Number(image, at + 32, 8)};
        if (segment.offset > image.size() || segment.size > image.size() - segment.offset ||
            segment.size > UINT64_MAX - segment.address)
            throw std::runtime_error("Invalid ELF executable segment");
        if (segment.size) segments.push_back(segment);
    }
    return segments;
}

size_t SiteOffset(Bytes image, std::span<const Segment> segments, uint64_t address, std::string_view encoding) {
    std::optional<size_t> offset;
    for (const auto& segment : segments) {
        if (address < segment.address) continue;
        const auto distance = address - segment.address;
        if (distance > segment.size || encoding.size() > segment.size - distance) continue;
        const auto candidate = static_cast<size_t>(segment.offset + distance);
        if (offset || std::memcmp(image.data() + candidate, encoding.data(), encoding.size()))
            throw std::runtime_error("Decoder bytes differ from ELF or match overlapping segments");
        offset = candidate;
    }
    if (!offset) throw std::runtime_error("Decoded instruction falls outside executable ELF");
    return *offset;
}

struct Section {
    uint64_t kind, flags, address, offset, size, link, stride;
};

bool Overlaps(uint64_t start, uint64_t size, uint64_t other, uint64_t other_size) {
    if (!size || !other_size) return false;
    return start <= other ? other - start < size : start - other < other_size;
}

bool ContainsRange(uint64_t start, uint64_t size, uint64_t address, uint64_t extent) {
    return address >= start && address - start <= size && extent <= size - (address - start);
}

// LLVM rejects some stripped AOSP symbol tables. Repair only the decoder's
// copy and check every reported site against the unchanged source image.
std::vector<char> NormalizeSymbolIndices(Bytes image, std::span<const Segment> segments) {
    const auto offset = Number(image, 40, 8);
    const auto count = Number(image, 60, 2);
    const auto names = Number(image, 62, 2);
    if (!count || count >= 0xff00 || names >= count || Number(image, 58, 2) != 64 ||
        offset > image.size() || count > (image.size() - offset) / 64)
        return {};
    std::vector<Section> sections;
    for (size_t i = 0; i < count; ++i) {
        const auto at = static_cast<size_t>(offset) + i * 64;
        sections.push_back({Number(image, at + 4, 4), Number(image, at + 8, 8),
            Number(image, at + 16, 8), Number(image, at + 24, 8), Number(image, at + 32, 8),
            Number(image, at + 40, 4), Number(image, at + 56, 8)});
    }
    if (sections[names].kind != 3) return {};
    const auto phoff = Number(image, 32, 8);
    const auto phsize = Number(image, 56, 2) * 56;
    std::vector<char> normalized(image.begin(), image.end());
    bool changed = false;
    for (const auto& section : sections) {
        if (section.kind != 2 && section.kind != 11) continue;
        if (section.stride != 24 || section.size % 24 || section.link >= count ||
            !ContainsRange(0, image.size(), section.offset, section.size) ||
            (section.flags & 4) || section.offset < 64 ||
            Overlaps(section.offset, section.size, phoff, phsize) ||
            Overlaps(section.offset, section.size, offset, count * 64))
            return {};
        for (const auto& other : sections) {
            if (&other != &section && other.kind != 0 && other.kind != 8 &&
                Overlaps(section.offset, section.size, other.offset, other.size))
                return {};
        }
        const auto& strings = sections[section.link];
        if (strings.kind != 3 || !ContainsRange(0, image.size(), strings.offset, strings.size))
            return {};
        const std::string_view names_table(image.data() + strings.offset, static_cast<size_t>(strings.size));
        for (size_t pos = static_cast<size_t>(section.offset); pos < section.offset + section.size; pos += 24) {
            const auto index = Number(image, pos + 6, 2);
            if (index < count || index >= 0xff00) continue;
            const auto info = Number(image, pos + 4, 1);
            const auto kind = info & 15;
            if (kind != 0 && kind != 1 && kind != 2 && kind != 10) return {};
            const auto name = Number(image, pos, 4);
            const auto end = names_table.find('\0', static_cast<size_t>(name));
            if (end == std::string_view::npos) return {};
            const auto value = Number(image, pos + 8, 8);
            const auto size = Number(image, pos + 16, 8);
            const auto extent = std::max<uint64_t>(size, 1);
            const auto label = names_table.substr(static_cast<size_t>(name), end - name);
            constexpr std::string_view rust = "rust_metadata_";
            const bool rust_metadata = section.kind == 11 && info == 0x11 && !value &&
                size && label.starts_with(rust) && label.size() > rust.size();
            uint64_t replacement = 0xfff1; // SHN_ABS for non-code metadata.
            const bool code = std::ranges::any_of(segments, [&](const auto& segment) {
                return Overlaps(segment.address, segment.size, value, extent);
            });
            if (!rust_metadata && (code || kind == 2 || kind == 10)) {
                for (size_t i = 0; i < sections.size(); ++i) {
                    const auto& candidate = sections[i];
                    if (candidate.kind != 1 || (candidate.flags & 6) != 6 ||
                        !ContainsRange(candidate.address, candidate.size, value, extent))
                        continue;
                    const bool file_backed = std::ranges::any_of(segments, [&](const auto& segment) {
                        return ContainsRange(segment.address, segment.size, candidate.address, candidate.size) &&
                            candidate.offset == segment.offset + (candidate.address - segment.address);
                    });
                    if (!file_backed) continue;
                    if (replacement != 0xfff1) return {};
                    replacement = i;
                }
                if (replacement == 0xfff1) return {};
            }
            normalized[pos + 6] = static_cast<char>(replacement & 255);
            normalized[pos + 7] = static_cast<char>(replacement >> 8);
            changed = true;
        }
    }
    if (!changed) return {};
    for (const auto& section : sections) {
        if ((section.flags & 4) && (section.kind == 8 ||
            !ContainsRange(0, image.size(), section.offset, section.size) ||
            std::memcmp(normalized.data() + section.offset, image.data() + section.offset,
                        static_cast<size_t>(section.size))))
            return {};
    }
    return normalized;
}

struct Site {
    uint64_t address;
    size_t offset;
    uint32_t number{};
    bool fused{};
};

struct SyscallSitesResult {
    std::vector<Site> standalone;
    std::vector<Site> fused;
};

struct DecodedInstruction {
    uint64_t address{};
    std::vector<unsigned char> bytes;
    std::string mnemonic;
    std::string operands;
};

std::optional<DecodedInstruction> DecodeInstruction(std::string_view line) {
    const auto colon = line.find(':');
    if (colon == line.npos) return {};
    auto address_text = line.substr(0, colon);
    const auto first = address_text.find_first_not_of(" \t");
    if (first == address_text.npos) return {};
    uint64_t address{};
    const auto [address_end, address_error] = std::from_chars(
        address_text.data() + first, address_text.data() + address_text.size(), address, 16);
    if (address_error != std::errc{} || address_end != address_text.data() + address_text.size()) return {};
    size_t cursor = colon + 1;
    const size_t instruction_separator = line.find('\t', cursor);
    const size_t bytes_end = instruction_separator == line.npos
        ? line.size() : instruction_separator;
    DecodedInstruction result;
    result.address = address;
    while (cursor < bytes_end) {
        while (cursor < bytes_end && (line[cursor] == ' ' || line[cursor] == '\t')) ++cursor;
        if (cursor + 2 > bytes_end || !std::isxdigit(static_cast<unsigned char>(line[cursor])) ||
            !std::isxdigit(static_cast<unsigned char>(line[cursor + 1]))) break;
        unsigned byte{};
        const auto [end, error] = std::from_chars(line.data() + cursor, line.data() + cursor + 2, byte, 16);
        if (error != std::errc{} || end != line.data() + cursor + 2) break;
        result.bytes.push_back(static_cast<unsigned char>(byte));
        cursor += 2;
    }
    cursor = instruction_separator == line.npos ? bytes_end : instruction_separator + 1;
    while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t')) ++cursor;
    const auto instruction = line.substr(cursor);
    const auto split = instruction.find_first_of(" \t");
    result.mnemonic = std::string(instruction.substr(0, split));
    if (split != instruction.npos) {
        const auto operands = instruction.find_first_not_of(" \t", split);
        if (operands != instruction.npos) result.operands = std::string(instruction.substr(operands));
    }
    return result;
}

SyscallSitesResult SyscallSites(Bytes image, std::span<const Segment> segments, const fs::path& decoder,
                                bool& normalized) {
    constexpr std::string_view opcode("\x0f\x05", 2);
    const TemporaryFile snapshot(fs::temp_directory_path());
    Write(snapshot.path(), image);
    const std::array args{std::wstring(L"-d"), snapshot.path().wstring()};
    std::string disassembly;
    try {
        disassembly = Decode(decoder, args);
    } catch (const std::runtime_error&) {
        const auto view = NormalizeSymbolIndices(image, segments);
        if (view.empty()) throw;
        Write(snapshot.path(), view);
        disassembly = Decode(decoder, args);
        normalized = true;
    }
    std::istringstream output(std::move(disassembly));
    std::vector<DecodedInstruction> instructions;
    std::vector<uint64_t> branch_targets;
    for (std::string line; std::getline(output, line);) {
        auto decoded = DecodeInstruction(line);
        if (!decoded || decoded->bytes.empty()) continue;
        if (decoded->mnemonic.starts_with('j') || decoded->mnemonic.starts_with("call")) {
            const auto operand = std::string_view(decoded->operands);
            const auto token_end = operand.find_first_of(" \t<,");
            auto token = operand.substr(0, token_end);
            if (token.starts_with("0x")) token.remove_prefix(2);
            uint64_t target{};
            const auto [target_end, target_error] = std::from_chars(
                token.data(), token.data() + token.size(), target, 16);
            if (!token.empty() && target_error == std::errc{} && target_end == token.data() + token.size())
                branch_targets.push_back(target);
        }
        instructions.push_back(std::move(*decoded));
    }

    const bool needs_function_ranges = std::ranges::any_of(instructions,
        [](const DecodedInstruction& instruction) {
            return winand::guest::IsGuestSoftwareInterruptMnemonic(instruction.mnemonic) &&
                !(instruction.bytes.size() == 1 && instruction.bytes[0] == 0xcc);
        });
    ElfFunctionRanges function_ranges;
    if (needs_function_ranges)
        function_ranges = read_elf_function_ranges_impl(decoder.wstring(), snapshot.path());

    SyscallSitesResult result;
    for (size_t i = 0; i < instructions.size(); ++i) {
        const auto& instruction = instructions[i];
        const bool syscall_candidate = instruction.mnemonic == "syscall";
        const bool software_interrupt_candidate =
            winand::guest::IsGuestSoftwareInterruptMnemonic(instruction.mnemonic);
        const bool system_transition_candidate =
            winand::guest::IsGuestSystemTransitionMnemonic(instruction.mnemonic);
        if (!syscall_candidate && !software_interrupt_candidate &&
            !system_transition_candidate)
            continue;
        if (software_interrupt_candidate &&
            !(instruction.bytes.size() == 1 && instruction.bytes[0] == 0xcc) &&
            !is_address_in_elf_function_range_impl(function_ranges, instruction.address))
            continue;
        const auto decoded = winand::guest::DecodeGuestInstruction(
            std::span<const uint8_t>(instruction.bytes.data(), instruction.bytes.size()),
            instruction.address);
        if (decoded.length != instruction.bytes.size())
            throw std::runtime_error("AOT disassembly line does not contain one complete instruction");
        winand::guest::GuestInstructionSemantics semantics{};
        std::string semantic_error;
        if (!winand::guest::ClassifyGuestInstruction(decoded, semantics, semantic_error))
            throw std::runtime_error(semantic_error.empty()
                ? "AOT disassembly contains an unsupported guest instruction"
                : semantic_error);
        const bool decoded_syscall =
            semantics.kind == winand::guest::GuestInstructionKind::syscall;
        if (syscall_candidate != decoded_syscall)
            throw std::runtime_error("AOT syscall mnemonic disagrees with decoded instruction bytes");
        if (!decoded_syscall) continue;
        if (!winand::guest::IsExactGuestSyscall(instruction.bytes))
            throw std::runtime_error("Unsupported decoded syscall encoding");
        bool fused = false;
        if (i && instructions[i - 1].address <= UINT64_MAX - 5 &&
            instructions[i - 1].address + 5 == instruction.address &&
            instructions[i - 1].bytes.size() == 5 && instructions[i - 1].bytes[0] == 0xb8 &&
            instructions[i - 1].mnemonic == "movl" &&
            (instructions[i - 1].operands.ends_with(", %eax") || instructions[i - 1].operands.ends_with(",%eax"))) {
            std::array<unsigned char, 7> sequence{};
            std::copy(instructions[i - 1].bytes.begin(), instructions[i - 1].bytes.end(), sequence.begin());
            std::copy(instruction.bytes.begin(), instruction.bytes.end(), sequence.begin() + 5);
            if (winand::elf::IsFusibleGuestSyscall(sequence, instructions[i - 1].address, branch_targets)) {
                uint32_t number{};
                std::memcpy(&number, sequence.data() + 1, sizeof(number));
                const auto offset = SiteOffset(image, segments, instructions[i - 1].address,
                                               {reinterpret_cast<const char*>(sequence.data()), sequence.size()});
                result.fused.push_back({instructions[i - 1].address, offset, number, true});
                fused = true;
            }
        }
        if (!fused) {
            const auto offset = SiteOffset(image, segments, instruction.address, opcode);
            result.standalone.push_back({instruction.address, offset, 0, false});
        }
    }
    return result;
}

} // namespace

ElfFunctionRanges ReadElfFunctionRanges(std::wstring_view llvm_objdump,
                                         const std::filesystem::path& elf) {
    return read_elf_function_ranges_impl(llvm_objdump, elf);
}

bool IsAddressInElfFunctionRange(const ElfFunctionRanges& ranges, uint64_t address) {
    return is_address_in_elf_function_range_impl(ranges, address);
}

fs::path NativePrepTool() {
    wchar_t configured[32768]{};
    const auto length = GetEnvironmentVariableW(L"WINAND_NATIVE_PREP",
                                                configured,
                                                static_cast<DWORD>(std::size(configured)));
    if (length && length < std::size(configured)) {
        const fs::path tool(std::wstring_view(configured, length));
        if (!fs::is_regular_file(tool))
            throw std::runtime_error("WINAND_NATIVE_PREP does not identify an existing file");
        return tool;
    }
    const auto bundled = ExecutableDirectory() / L"winand_native_prep.exe";
    if (fs::is_regular_file(bundled)) return bundled;
    throw std::runtime_error("winand_native_prep.exe is missing beside winand.exe; set WINAND_NATIVE_PREP to an explicit path");
}

std::vector<char> PrepareApkTls(Bytes image) {
    const auto planner = NativePrepTool();
    const TemporaryFile snapshot(fs::temp_directory_path());
    struct GeneratedFiles {
        const fs::path& input;
        ~GeneratedFiles() {
            for (const auto* suffix : {L".winand-tls.bin", L".winand-syscalls.bin", L".winand-syscalls.elf"}) {
                std::error_code ignored;
                fs::remove(input.wstring() + suffix, ignored);
            }
        }
    } cleanup{snapshot.path()};
    Write(snapshot.path(), image);
    std::wstring decoder(32768, L'\0');
    const auto length = GetEnvironmentVariableW(L"WINAND_LLVM_OBJDUMP", decoder.data(),
                                                static_cast<DWORD>(decoder.size()));
    if (length >= decoder.size()) throw std::runtime_error("WINAND_LLVM_OBJDUMP path is too long");
    decoder.resize(length);
    const auto resolved = FindDecoder(decoder.empty() ? "llvm-objdump" : encode_text(decoder, Encoding::Utf8));
    const std::wstring args[]{L"aot-plan", snapshot.path().wstring(), L"--objdump", resolved.wstring()};
    Decode(planner, args);
    const PackageFile plan(snapshot.path().wstring() + L".winand-tls.bin");
    return {plan.bytes().begin(), plan.bytes().end()};
}

PreparedSyscalls PrepareApkSyscalls(Bytes image, Bytes package) {
    if (image.size() < 64 || std::memcmp(image.data(), "\x7f" "ELF\x02\x01\x01", 7) ||
        Number(image, 16, 2) != 3 || Number(image, 18, 2) != 62)
        throw std::runtime_error("APK x86-64 native member is not an ELF shared object");
    const auto segments = ExecutableSegments(image);
    std::wstring override_path(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"WINAND_LLVM_OBJDUMP", override_path.data(),
                                                 static_cast<DWORD>(override_path.size()));
    if (length >= override_path.size()) throw std::runtime_error("WINAND_LLVM_OBJDUMP path is too long");
    override_path.resize(length);
    const auto decoder = FindDecoder(override_path.empty() ? "llvm-objdump" : encode_text(override_path, Encoding::Utf8));
    bool normalized = false;
    const auto sites = SyscallSites(image, segments, decoder, normalized);
    PreparedSyscalls result;
    result.executable.assign(image.begin(), image.end());
    std::vector<Site> all_sites = sites.standalone;
    all_sites.insert(all_sites.end(), sites.fused.begin(), sites.fused.end());
    std::ranges::sort(all_sites, {}, &Site::address);
    uint64_t previous_end = 0;
    std::set<size_t> offsets;
    for (const auto& site : all_sites) {
        const size_t length = site.fused ? 7 : 2;
        const auto syscall_offset = site.offset + (site.fused ? 5 : 0);
        if (site.address < previous_end || site.offset > image.size() || length > image.size() - site.offset ||
            syscall_offset > image.size() - 2 || !offsets.insert(syscall_offset).second ||
            !offsets.insert(syscall_offset + 1).second || image[syscall_offset] != '\x0f' ||
            image[syscall_offset + 1] != '\x05')
            throw std::runtime_error("Overlapping or invalid guest syscall site");
        const std::span source_syscall(reinterpret_cast<const uint8_t*>(
            image.data() + syscall_offset), size_t{2});
        std::array<uint8_t, 2> gateway_trap{};
        if (!winand::guest::EmitGuestSyscallGatewayTrap(source_syscall, gateway_trap))
            throw std::runtime_error("Shared WUGE syscall backend rejected the recorded site");
        std::copy(gateway_trap.begin(), gateway_trap.end(),
                  result.executable.begin() + static_cast<std::ptrdiff_t>(syscall_offset));
        previous_end = site.address + length;
    }

    // WASYSP03 records that the preparation-time decoder completed coverage
    // over every executable section, including when no syscall sites exist.
    // It also commits to the shared policy that rejects software interrupts
    // and unsupported system transitions. Runtime binds this evidence to the
    // exact source bytes and validates all declared syscall records.
    result.plan.insert(result.plan.end(),
        winand::guest::kPreparedSyscallPlanMagic.begin(),
        winand::guest::kPreparedSyscallPlanMagic.end());
    AppendLittle<uint32_t>(result.plan,
        winand::guest::kPreparedSyscallPlanVersion);
    AppendLittle<uint32_t>(result.plan, (normalized ? 1u : 0u) | (1u << 1));
    AppendLittle<uint32_t>(result.plan, static_cast<uint32_t>(sites.standalone.size()));
    AppendLittle<uint32_t>(result.plan, static_cast<uint32_t>(sites.fused.size()));
    AppendHash(result.plan, image);
    AppendHash(result.plan, package);
    AppendHash(result.plan, result.executable);
    for (const auto& site : all_sites) {
        AppendLittle<uint64_t>(result.plan, site.address);
        AppendLittle<uint64_t>(result.plan, site.offset);
        AppendLittle<uint32_t>(result.plan, site.number);
        result.plan.push_back(site.fused ? 1 : 0);
        result.plan.push_back(site.fused ? 7 : 2);
        AppendLittle<uint16_t>(result.plan, 0);
    }
    return result;
}

namespace {

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        wchar_t base[MAX_PATH]{};
        if (!GetTempPathW(MAX_PATH, base))
            throw std::runtime_error("Cannot locate the temporary directory");
        for (int attempt = 0; attempt < 16; ++attempt) {
            uint64_t nonce{};
            if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
                throw std::runtime_error("Cannot generate a temporary directory name");
            candidate_ = fs::path(base) /
                (L"winand-app-bundle-" + std::to_wstring(nonce));
            std::error_code ec;
            if (fs::create_directory(candidate_, ec)) return;
        }
        throw std::runtime_error("Cannot create a temporary directory");
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(candidate_, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    const fs::path& path() const { return candidate_; }
private:
    fs::path candidate_;
};

void WriteBytes(const fs::path& path, std::span<const char> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
}

// Locates the staged AOSP system tree used for bundle capture: explicit
// WINAND_SYSTEM_ROOT override, then layouts relative to this executable
// (build tree and flat install layouts).
std::optional<fs::path> ResolveCaptureSystemRoot(const fs::path& exe_dir) {
    const auto usable = [](const fs::path& root) {
        std::error_code ec;
        return !root.empty() && fs::is_regular_file(
            root / L"apex/com.android.art/lib64/libart.so", ec);
    };
    wchar_t override_path[32768]{};
    const auto length = GetEnvironmentVariableW(L"WINAND_SYSTEM_ROOT", override_path,
                                                static_cast<DWORD>(std::size(override_path)));
    if (length && length < std::size(override_path)) {
        const fs::path root(std::wstring_view(override_path, length));
        if (usable(root)) return root;
    }
    for (const auto& candidate : {
             exe_dir / L"system",
             exe_dir / L"winandsys/system",
             exe_dir / L"../winandsys/system",
             exe_dir / L"../../winandsys/system",
             exe_dir / L"../../../winandsys/system"}) {
        const auto normalized = candidate.lexically_normal();
        if (usable(normalized)) return normalized;
    }
    return std::nullopt;
}

} // namespace

std::vector<char> CaptureAppBundle(std::span<const AppBundleLibrary> libraries) {
    if (libraries.empty()) return {};
    wchar_t enabled[16]{};
    const auto enabled_length = GetEnvironmentVariableW(L"WINAND_CAPTURE_APP_BUNDLE",
                                                        enabled,
                                                        static_cast<DWORD>(std::size(enabled)));
    if (enabled_length && enabled_length < std::size(enabled) &&
        std::wstring_view(enabled, enabled_length) == L"0")
        return {};
    const auto planner = NativePrepTool();
    const auto system_root = ResolveCaptureSystemRoot(ExecutableDirectory());
    if (!system_root) return {};
    const TemporaryDirectory directory;
    std::vector<std::wstring> lib_paths;
    lib_paths.reserve(libraries.size());
    for (const auto& library : libraries) {
        const auto path = directory.path() / utf16(library.name);
        WriteBytes(path, library.image);
        WriteBytes(path.wstring() + L".winand-tls.bin", library.tls_plan);
        if (!library.syscall_plan.empty()) {
            WriteBytes(path.wstring() + L".winand-syscalls.bin", library.syscall_plan);
            if (!library.syscall_image.empty())
                WriteBytes(path.wstring() + L".winand-syscalls.elf", library.syscall_image);
        }
        lib_paths.push_back(path.wstring());
    }
    const auto app_out = directory.path() / L"app-bundle.bin";
    // Resolve the ART bridge from the explicit runtime layout that owns
    // the staged system tree (sibling bin/ directory). The bundled prep
    // tool itself does not require winandsys DLLs beside winand.exe.
    const auto bridge = system_root->parent_path() / L"bin" / L"winand_art_bridge.dll";
    // "-" selects app-only capture: restore the prebuilt staging
    // framework-bundle.bin instead of recapturing the framework per app.
    std::vector<std::wstring> args{
        L"capture-bundle", system_root->wstring(), L"-",
        app_out.wstring(), L"--bridge", bridge.wstring(),
        std::to_wstring(lib_paths.size())};
    args.insert(args.end(), lib_paths.begin(), lib_paths.end());
    Decode(planner, args);
    const PackageFile bundle(app_out);
    return {bundle.bytes().begin(), bundle.bytes().end()};
}

} // namespace winand::cli
