#include "native_preparation.h"
#include "package_file.h"
#include "guest_fips.h"
#include "guest_fs_patch.h"
#include "winand/guest_syscall_fast_path.h"
#include "winand/guest_instruction_decoder.h"
#include "winand/guest_segment_base_thunk.h"
#include "aosp_symbol_archive.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<char>;
struct Segment {
    uint64_t begin, end, offset;
};
static void Need(bool ok, const char *message);
struct Site {
    uint64_t address, offset;
    std::array<unsigned char, 15> bytes{};
    uint8_t size = 0;
    std::string instruction;
};
using SiteMap = std::unordered_map<uint64_t, Site>;

static Site MakeSite(uint64_t address, uint64_t offset, std::span<const char> bytes,
                     std::string instruction = {}) {
    Need(bytes.size() <= 15, "decoded guest TLS instruction exceeds 15 bytes");
    Site site{};
    site.address = address;
    site.offset = offset;
    site.size = static_cast<uint8_t>(bytes.size());
    std::transform(bytes.begin(), bytes.end(), site.bytes.begin(),
                   [](char byte) { return static_cast<unsigned char>(byte); });
    site.instruction = std::move(instruction);
    return site;
}

static uint64_t ParseHex(std::string_view);
static std::pair<std::vector<Site>, std::vector<Site>> Analyze(
    std::string_view, std::span<const char>, const std::vector<Segment>&,
    const std::wstring&, const fs::path&, bool);
static void AnalyzeDecodedLine(std::string_view, std::span<const char>,
                               const std::vector<Segment>&, const std::wstring&,
                               const fs::path&, SiteMap&, SiteMap&,
                               std::vector<Site>* sequential_sites = nullptr);
static std::pair<std::vector<Site>, std::vector<Site>> FinishAnalysis(
    SiteMap&&, SiteMap&&);

static void Need(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

static uint64_t ReadLE(std::span<const char> b, size_t at, size_t n) {
    Need(at <= b.size() && n <= b.size() - at, "truncated ELF image");
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i)
        v |= uint64_t(uint8_t(b[at + i])) << (8 * i);
    return v;
}

static std::wstring Quote(std::wstring_view s) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}

static std::wstring FindExe(std::wstring name) {
    if (fs::path(name).has_parent_path())
        return fs::absolute(name).wstring();
    DWORD need = SearchPathW(nullptr, name.c_str(), L".exe", 0, nullptr, nullptr);
    Need(need != 0, "cannot find llvm-objdump");
    std::wstring path(need, L'\0');
    DWORD got = SearchPathW(nullptr, name.c_str(), L".exe", need, path.data(), nullptr);
    Need(got && got < need, "cannot resolve llvm-objdump path");
    path.resize(got);
    return path;
}

static bool HasSegmentBaseMnemonic(std::string_view line) {
    constexpr std::array<std::string_view, 5> mnemonics{
        "rdfsbase", "rdgsbase", "wrfsbase", "wrgsbase", "swapgs"};
    return std::ranges::any_of(mnemonics,
        [line](std::string_view mnemonic) { return line.find(mnemonic) != line.npos; });
}

static std::string Run(const std::wstring &exe, const std::vector<std::wstring> &args,
                       std::function<void(std::string_view)> consume_line = {},
                       bool retain_nterp_candidates = false, bool retain_all_lines = false) {
    wchar_t tmp[MAX_PATH]{};
    Need(GetTempPathW(MAX_PATH, tmp) != 0, "cannot locate temporary directory");
    wchar_t out_name[MAX_PATH]{}, err_name[MAX_PATH]{};
    Need(GetTempFileNameW(tmp, L"WAG", 0, out_name) && GetTempFileNameW(tmp, L"WAG", 0, err_name),
         "cannot create objdump output files");
    struct Cleanup {
        wchar_t *a;
        wchar_t *b;
        ~Cleanup() {
            DeleteFileW(a);
            DeleteFileW(b);
        }
    } cleanup{out_name, err_name};
    SECURITY_ATTRIBUTES inherited{sizeof(inherited), nullptr, TRUE};
    HANDLE out = CreateFileW(out_name, GENERIC_WRITE, FILE_SHARE_READ, &inherited, TRUNCATE_EXISTING,
                             FILE_ATTRIBUTE_TEMPORARY, nullptr);
    HANDLE err = CreateFileW(err_name, GENERIC_WRITE, FILE_SHARE_READ, &inherited, TRUNCATE_EXISTING,
                             FILE_ATTRIBUTE_TEMPORARY, nullptr);
    HANDLE in =
        CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);
    Need(out != INVALID_HANDLE_VALUE && err != INVALID_HANDLE_VALUE && in != INVALID_HANDLE_VALUE,
         "cannot redirect objdump");
    struct Close {
        HANDLE h;
        ~Close() {
            if (h && h != INVALID_HANDLE_VALUE)
                CloseHandle(h);
        }
    } co{out}, ce{err}, ci{in};
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out;
    si.hStdError = err;
    std::wstring cmd = Quote(exe);
    for (const auto &a : args)
        cmd += L" " + Quote(a);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "cannot start llvm-objdump");
    CloseHandle(pi.hThread);
    Close process{pi.hProcess};
    if (WaitForSingleObject(pi.hProcess, 120000) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        throw std::runtime_error("llvm-objdump timed out");
    }
    CloseHandle(co.h);
    co.h = nullptr;
    CloseHandle(ce.h);
    ce.h = nullptr;
    CloseHandle(ci.h);
    ci.h = nullptr;
    DWORD code{};
    Need(GetExitCodeProcess(pi.hProcess, &code) != 0, "cannot read llvm-objdump exit status");
    if (code != 0) {
        winand::PackageFile diagnostics(err_name);
        const auto bytes = diagnostics.bytes();
        winand::PackageFile output(out_name);
        const auto out_bytes = output.bytes();
        throw std::runtime_error("llvm-objdump failed (" + std::to_string(code) +
                                 "): " + std::string(bytes.begin(), bytes.end()) +
                                 std::string(out_bytes.begin(), out_bytes.end()));
    }
    std::ifstream decoded(out_name, std::ios::binary);
    Need(static_cast<bool>(decoded), "cannot read llvm-objdump output");
    std::string relevant;
    std::string line;
    while (std::getline(decoded, line)) {
        if (retain_all_lines || line.find("%gs:") != std::string::npos || line.find("%fs:") != std::string::npos ||
            line.ends_with("syscall") || HasSegmentBaseMnemonic(line) ||
            (retain_nterp_candidates && (line.find("65 48") != std::string::npos ||
                                         line.find("65 4c") != std::string::npos))) {
            if (consume_line) {
                consume_line(line);
            } else {
                relevant.append(line);
                relevant.push_back('\n');
            }
        }
    }
    Need(decoded.eof(), "cannot read llvm-objdump output");
    return relevant;
}

static std::vector<Segment> ExecutableSegments(std::span<const char> image) {
    Need(image.size() >= 64 &&
             std::memcmp(image.data(),
                         "\x7f"
                         "ELF\x02\x01\x01",
                         7) == 0 &&
             ReadLE(image, 16, 2) == 3 && ReadLE(image, 18, 2) == 62,
         "expected little-endian x86-64 ELF shared object");
    const auto phoff = ReadLE(image, 32, 8), entsize = ReadLE(image, 54, 2), count = ReadLE(image, 56, 2);
    Need(entsize == 56 && phoff <= image.size() && count <= (image.size() - phoff) / 56, "invalid ELF program headers");
    std::vector<Segment> result;
    for (size_t i = 0; i < count; ++i) {
        const size_t p = static_cast<size_t>(phoff) + i * 56;
        if (ReadLE(image, p, 4) != 1 || !(ReadLE(image, p + 4, 4) & 1))
            continue;
        const auto offset = ReadLE(image, p + 8, 8), address = ReadLE(image, p + 16, 8),
                   size = ReadLE(image, p + 32, 8);
        Need(offset <= image.size() && size <= image.size() - offset && size <= UINT64_MAX - address,
             "invalid executable ELF segment");
        if (size)
            result.push_back({address, address + size, offset});
    }
    return result;
}

static Bytes DecoderSnapshot(std::span<const char> image) {
    Bytes snapshot(image.begin(),image.end());
    if (image.size()<64) return snapshot;
    const uint64_t section_offset=ReadLE(image,40,8);
    const uint64_t section_entry_size=ReadLE(image,58,2);
    uint64_t section_count=ReadLE(image,60,2);
    if (!section_offset || !section_entry_size) return snapshot;
    Need(section_entry_size==64 && section_offset<=image.size() &&
         section_entry_size<=image.size()-section_offset,
         "invalid ELF section table for AOT decoder");
    if (!section_count) section_count=ReadLE(image,section_offset+32,8);
    Need(section_count<=(image.size()-section_offset)/section_entry_size,
         "truncated ELF section table for AOT decoder");

    constexpr uint64_t sht_symtab=2, sht_dynsym=11, shn_loreserve=0xff00, shn_abs=0xfff1;
    for (uint64_t section=0;section<section_count;++section) {
        const uint64_t header=section_offset+section*section_entry_size;
        const uint64_t type=ReadLE(image,header+4,4);
        if (type!=sht_symtab && type!=sht_dynsym) continue;
        const uint64_t offset=ReadLE(image,header+24,8);
        const uint64_t size=ReadLE(image,header+32,8);
        const uint64_t entry_size=ReadLE(image,header+56,8);
        if (!size) continue;
        Need(entry_size>=24 && size%entry_size==0 && offset<=image.size() &&
             size<=image.size()-offset,
             "invalid ELF symbol table for AOT decoder");
        for (uint64_t entry=0;entry<size;entry+=entry_size) {
            const uint64_t index_offset=offset+entry+6;
            const uint64_t index=ReadLE(image,index_offset,2);
            if (index<section_count || index>=shn_loreserve) continue;
            // An executable PT_LOAD may also contain .dynsym. Protect the
            // instruction sections that objdump actually disassembles.
            for (uint64_t i=0;i<section_count;++i) {
                const auto code=section_offset+i*section_entry_size;
                if (!(ReadLE(image,code+8,8)&4) || ReadLE(image,code+4,4)==8) continue;
                const auto start=ReadLE(image,code+24,8), length=ReadLE(image,code+32,8);
                Need(start<=image.size() && length<=image.size()-start,
                     "invalid ELF executable section for AOT decoder");
                if (length && index_offset<start+length && start<index_offset+2)
                    throw std::runtime_error(
                        "invalid ELF symbol index overlaps executable bytes; refusing to normalize decoder snapshot");
            }
            // llvm-objdump rejects ordinary section indexes beyond e_shnum.
            // Use SHN_ABS only in the disposable decoder input; the source ELF,
            // hashes, and emitted instruction records always use original bytes.
            snapshot[static_cast<size_t>(index_offset)]=static_cast<char>(shn_abs&0xff);
            snapshot[static_cast<size_t>(index_offset+1)]=static_cast<char>(shn_abs>>8);
        }
    }
    return snapshot;
}

// WATLS003 record (117 bytes): v2's 115 bytes plus anchor_fixup/flags.
// flags bit 0: the thunk resolves its guest base through the TEB-anchored
// GuestThreadState (anchor_fixup marks the GS-absolute placeholder that the
// loader binds to 0x1480 + anchor_index*8); the ctx base-offset load and all
// guest displacements are baked. v2 records (flags=0 semantics) keep the
// Windows-TLS-vector binding for previously prepared bundles. Flag bit 1
// marks a direct RDFSBASE/WRFSBASE/RDGSBASE/WRGSBASE instruction and causes
// the loader to verify the complete shared-emitter thunk.
#pragma pack(push, 1)
struct TlsRecord {
    uint64_t address, target;
    uint8_t is_fs, instruction_size, thunk_size, first_fixup, second_fixup;
    std::array<unsigned char, 15> original, replacement;
    std::array<unsigned char, 64> thunk;
    uint8_t anchor_fixup, flags;
};
#pragma pack(pop)
static_assert(sizeof(TlsRecord) == 117);
inline constexpr uint8_t kTlsRecordAnchorFlag = 0x01;
inline constexpr uint8_t kTlsRecordSegmentBaseFlag = 0x02;

static void AppendRelativeJump(std::vector<unsigned char>& output, uint64_t from, uint64_t to,
                               unsigned char opcode = 0xe9) {
    Need(from <= UINT64_MAX - 5 && to <= INT64_MAX && from + 5 <= INT64_MAX, "TLS branch address overflow");
    const auto distance = static_cast<int64_t>(to) - static_cast<int64_t>(from + 5);
    Need(distance >= INT32_MIN && distance <= INT32_MAX, "TLS thunk is outside rel32 range");
    output.push_back(opcode);
    const auto disp = static_cast<int32_t>(distance);
    const auto* raw = reinterpret_cast<const unsigned char*>(&disp);
    output.insert(output.end(), raw, raw + sizeof(disp));
}

static void
TlsTemplate(std::span<const unsigned char> encoding, uint64_t address, uint64_t target, bool fs,
            std::vector<unsigned char>& replacement, std::vector<unsigned char>& code,
            unsigned& first_fixup, unsigned& second_fixup, unsigned& anchor_fixup) {
    replacement.clear();
    code.clear();
    first_fixup = second_fixup = anchor_fixup = 0;
    auto emit = [&](std::initializer_list<unsigned char> bytes) { code.insert(code.end(), bytes); };
    auto disp = [&](uint32_t value, bool fix = false) {
        if (fix) {
            if (!first_fixup) first_fixup = static_cast<unsigned>(code.size());
            else second_fixup = static_cast<unsigned>(code.size());
        }
        const auto* raw = reinterpret_cast<const unsigned char*>(&value);
        code.insert(code.end(), raw, raw + sizeof(value));
    };
    const auto decoded = winand::guest::DecodeGuestCode(encoding, address);
    Need(decoded.size() == 1 && decoded.front().length == encoding.size(),
         "prepared TLS site is not exactly one decoded instruction");
    if (decoded.front().is_segment_base_instruction) {
        winand::guest::GuestSegmentBasePatch patch{};
        Need(decoded.front().segment_base_operation !=
                 winand::guest::GuestSegmentBaseOperation::swap_gs &&
             winand::guest::EmitGuestSegmentBasePatch(
                 decoded.front().segment_base_operation,
                 decoded.front().segment_base_register,
                 decoded.front().segment_base_width,
                 static_cast<uint8_t>(encoding.size()), address, target, 0, patch),
             "unsupported guest segment-base instruction");
        replacement.assign(patch.replacement.begin(),
                           patch.replacement.begin() + patch.replacement_size);
        code.assign(patch.thunk.begin(), patch.thunk.begin() + patch.thunk_size);
        anchor_fixup = patch.anchor_fixup;
        return;
    }
    auto memory = [&](unsigned scratch, unsigned operation, unsigned operand, uint32_t displacement,
                      bool wide = true, bool escaped = false, bool fix = false) {
        const unsigned low = scratch & 7, high = scratch >> 3;
        emit({static_cast<unsigned char>((wide ? 0x48 : 0x40) | ((operand >> 3) << 2) | high)});
        if (escaped) emit({0x0f});
        emit({static_cast<unsigned char>(operation), static_cast<unsigned char>(0x80 | ((operand & 7) << 3) | low)});
        if (low == 4) emit({0x24});
        disp(displacement, fix);
    };
    // WATLS003 anchor base load: mov scratch, gs:[anchor placeholder] ->
    // GuestThreadState*; mov scratch, [scratch + ctx_base_off]. The loader
    // binds the placeholder to 0x1480 + anchor_index*8 (probe-validated).
    auto load_base = [&](unsigned scratch, uint32_t ctx_base_off) {
        const unsigned low = scratch & 7, high = scratch >> 3;
        emit({0x65, static_cast<unsigned char>(0x48 | (high << 2)), 0x8b,
              static_cast<unsigned char>((low << 3) | 4), 0x25});
        anchor_fixup = static_cast<unsigned>(code.size());
        const uint32_t placeholder = 0;
        const auto* raw = reinterpret_cast<const unsigned char*>(&placeholder);
        code.insert(code.end(), raw, raw + sizeof(placeholder));
        memory(scratch, 0x8b, scratch, ctx_base_off);
    };
    bool call = false;
    if (fs) {
        Need(encoding.size() == 9 && encoding[0] == 0x64 &&
             (encoding[1] == 0x48 || encoding[1] == 0x4c) && encoding[2] == 0x8b &&
             (encoding[3] & 0xc7) == 4 && encoding[4] == 0x25 &&
             encoding[5] <= winand::elf::kLastGuestFsOffset &&
             encoding[5] % 8 == 0 && !encoding[6] && !encoding[7] && !encoding[8],
             "unsupported guest FS load");
        const unsigned reg = ((encoding[3] >> 3) & 7) | ((encoding[1] & 4) << 1);
        Need(reg != 4, "guest FS load cannot use RSP as scratch");
        load_base(reg, winand::elf::kGuestFsBaseCtxOffset);
        // fs:0 IS the guest FS base (TLS_SLOT_SELF): the final load is elided.
        if (encoding[5] != 0) memory(reg, 0x8b, reg, encoding[5]);
    } else if (encoding.size() == 5 && std::equal(encoding.begin(), encoding.end(),
               std::array<unsigned char, 5>{0x65,0x67,0x4c,0x8b,0x30}.begin())) {
        emit({0x48,0x8d,0x64,0x24,0x80,0x41,0x53});
        load_base(14, winand::elf::kGuestGsBaseCtxOffset);
        emit({0x41,0x89,0xc3,0x4f,0x8b,0x34,0x1e,0x41,0x5b,0x48,0x8d,0xa4,0x24,0x80,0,0,0});
    } else if (!fs && (encoding.size() == 10 || encoding.size() == 11) &&
               encoding[0] == 0x65 && encoding[1] == 0xf0) {
        const bool has_rex = encoding.size() == 11 && (encoding[2] & 0xf0) == 0x40;
        const size_t opcode_at = has_rex ? 3 : 2;
        const size_t modrm_at = opcode_at + 2;
        const size_t displacement_at = modrm_at + 2;
        Need(encoding[opcode_at] == 0x0f && encoding[opcode_at + 1] == 0xb1 &&
             (encoding[modrm_at] & 0xc7) == 0x04 && encoding[modrm_at + 1] == 0x25 &&
             (!has_rex || (encoding[2] & 0x03) == 0), "unsupported guest GS atomic instruction");
        // Preserve the lock cmpxchg semantics while replacing the GS absolute
        // slot with [TLS-base + displacement]. Save the scratch register
        // without changing flags; push/pop preserve cmpxchg's condition codes.
        const unsigned source = ((encoding[modrm_at] >> 3) & 7) |
            ((has_rex && (encoding[2] & 4)) ? 8 : 0);
        const unsigned scratch = source == 10 ? 11 : 10;
        emit({0x41, static_cast<unsigned char>(0x50 + (scratch & 7))});
        load_base(scratch, winand::elf::kGuestGsBaseCtxOffset);
        const unsigned char rex = static_cast<unsigned char>((has_rex ? encoding[2] : 0x40) | 0x01);
        const unsigned char modrm = static_cast<unsigned char>(
            0x80 | (encoding[modrm_at] & 0x38) | (scratch & 7));
        emit({0xf0, rex, 0x0f, 0xb1, modrm});
        uint32_t displacement{};
        std::memcpy(&displacement, encoding.data() + displacement_at, sizeof(displacement));
        disp(displacement);
        emit({0x41, static_cast<unsigned char>(0x58 + (scratch & 7))});
    } else {
        Need(encoding.size() >= 8 && encoding[0] == 0x65, "unsupported guest GS encoding");
        const unsigned char prefix = encoding[1];
        const bool narrow_compare = prefix == 0x83,
                   test = prefix == 0xf7 ||
                       ((prefix == 0x48 || prefix == 0x4c) && encoding[2] == 0xf7),
                   immediate = prefix == 0xc7 ||
                       ((prefix == 0x48 || prefix == 0x4c) && encoding[2] == 0xc7),
                   narrow_load = prefix == 0x8b, rex_narrow_load = prefix == 0x44,
                   call_indirect = prefix == 0xff && encoding[2] == 0x14,
                   push = prefix == 0xff && encoding[2] == 0x34;
        call = call_indirect;
        const bool no_rex = narrow_compare || (test && prefix == 0xf7) ||
            (immediate && prefix == 0xc7) || narrow_load || call_indirect || push;
        const bool zero_extend = prefix == 0x0f && encoding[2] == 0xb7;
        const bool word_store = prefix == 0x66 && encoding[2] == 0x89;
        const auto opcode_at = no_rex ? 1u : 2u;
        Need(opcode_at < encoding.size(), "invalid guest GS encoding");
        const auto opcode = encoding.subspan(opcode_at);
        const bool compare = opcode[0] == 0x83, compare_register = opcode[0] == 0x39;
        const bool store = opcode[0] == 0x89 || immediate, load = opcode[0] == 0x8b || zero_extend;
        const bool rex_immediate = (prefix == 0x48 || prefix == 0x4c) && (test || immediate);
        const size_t length = test || immediate ? (rex_immediate ? 13 : 12) :
            (compare && !narrow_compare ? 10 :
             (rex_narrow_load ? 9 : (narrow_load || call_indirect || push ? 8 : 9)));
        const bool narrow_register = compare_register && prefix == 0x44;
        Need(encoding.size() == length &&
             (no_rex || zero_extend || word_store || narrow_register || rex_narrow_load ||
              prefix == 0x48 || prefix == 0x4c) &&
             (call_indirect || push || test || load || store || compare || compare_register) &&
             (!(test || immediate) || opcode[1] == 4) && (opcode[1] & 0xc7) == 4 && opcode[2] == 0x25 &&
             (!compare || (opcode[1] == 0x3c && (narrow_compare || prefix == 0x48))),
             "unsupported guest GS encoding");
        const unsigned reg = (opcode[1] >> 3) & 7;
        const unsigned extension = no_rex || zero_extend || word_store ? 0 : (prefix >> 2) & 1;
        const bool stack = reg == 4 && !extension;
        Need(!load || !stack, "guest GS load cannot use RSP as scratch");
        const unsigned source = reg + 8 * extension;
        const unsigned scratch = load ? source : (source == 11 ? 10 : 11);
        if (!load && !call_indirect) {
            emit({0x48,0x8d,0x64,0x24,0x80,static_cast<unsigned char>(0x41),static_cast<unsigned char>(0x50 + (scratch & 7))});
            if (stack) emit({0x41,0x52,0x4c,0x8d,0x94,0x24,0x90,0,0,0});
        }
        load_base(scratch, winand::elf::kGuestGsBaseCtxOffset);
        uint32_t displacement{};
        std::memcpy(&displacement, opcode.data() + 3, sizeof(displacement));
        const unsigned operand = stack ? 10 : source;
        if (call_indirect) { memory(scratch,0x8b,scratch,displacement); emit({0x41,0xff,0xe3}); }
        else if (push) { memory(scratch,0x8b,scratch,displacement); emit({0x4c,0x89,0x9c,0x24,0x80,0,0,0}); }
        else if (test || immediate) {
            memory(scratch, opcode[0], 0, displacement, rex_immediate);
            code.insert(code.end(), opcode.begin() + 7, opcode.begin() + 11);
        }
        else if (compare) { memory(scratch,0x83,7,displacement,!narrow_compare); emit({opcode[7]}); }
        else if (compare_register) memory(scratch,0x39,operand,displacement,!narrow_register);
        else if (zero_extend) memory(scratch,0xb7,source,displacement,false,true);
        else if (word_store) { emit({0x66}); memory(scratch,0x89,operand,displacement,false); }
        else memory(scratch,store ? 0x89 : 0x8b,operand,displacement,
                    !(narrow_load || rex_narrow_load));
        if (!load && !call_indirect) {
            if (stack) emit({0x41,0x5a});
            emit({static_cast<unsigned char>(0x41),static_cast<unsigned char>(0x58 + (scratch & 7)),
                  0x48,0x8d,0xa4,0x24,static_cast<unsigned char>(push ? 0x78 : 0x80),0,0,0});
        }
    }
    if (call) {
        const size_t prefix = encoding.size() - 5;
        replacement.assign(prefix, 0x90);
        AppendRelativeJump(replacement, address + prefix, target, 0xe8);
    } else {
        AppendRelativeJump(replacement, address, target);
        replacement.resize(encoding.size(), 0x90);
        AppendRelativeJump(code, target + code.size(), address + encoding.size());
    }
    // WATLS003 anchor templates carry exactly the anchor fixup; the old
    // vector index/slot fixups are gone (ctx offsets are baked constants).
    Need(code.size() <= 64 && anchor_fixup && !first_fixup && !second_fixup,
         "guest TLS thunk exceeds slot");
}

static void WriteAtomic(const fs::path&, std::span<const char>);

static std::array<unsigned char, 32> Sha256Bytes(std::span<const char> data) {
    std::array<unsigned char, 32> hash{};
    Need(data.size() <= ULONG_MAX && BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
         reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()),
         hash.data(), static_cast<ULONG>(hash.size())) >= 0, "SHA-256 failed");
    return hash;
}

static uint64_t MappedImageEnd(std::span<const char> image) {
    const auto phoff=ReadLE(image,32,8), entsize=ReadLE(image,54,2), count=ReadLE(image,56,2);
    Need(entsize==56 && phoff<=image.size() && count<=(image.size()-phoff)/56,
         "invalid ELF program headers");
    uint64_t end=0;
    for (size_t i=0;i<count;++i) {
        const size_t p=static_cast<size_t>(phoff)+i*56;
        if (ReadLE(image,p,4)!=1) continue;
        const auto address=ReadLE(image,p+16,8), size=ReadLE(image,p+40,8);
        Need(size<=UINT64_MAX-address,"ELF load segment address overflow");
        end=std::max(end,address+size);
    }
    Need(end<=UINT64_MAX-4095,"ELF mapped image extent overflow");
    const auto rounded=(end+4095)&~uint64_t{4095};
    Need(rounded>=end,"ELF mapped image extent overflow");
    return rounded;
}

static std::vector<char> PackAotTls(std::span<const char> image, std::span<const Site> gs,
                                    std::span<const Site> fs_sites,
                                    std::span<const char> translated) {
    const auto segments = ExecutableSegments(image);
    const uint64_t end = MappedImageEnd(image);
    struct Candidate { const Site* site; bool fs; bool segment_base; };
    std::vector<Candidate> candidates;
    candidates.reserve(gs.size() + fs_sites.size());
    auto append_candidates = [&](std::span<const Site> sites, bool default_fs) {
        for (const auto& site : sites) {
            const auto decoded = winand::guest::DecodeGuestCode(
                std::span<const uint8_t>(site.bytes.data(), site.size), site.address);
            Need(decoded.size() == 1 && decoded.front().length == site.size,
                 "prepared guest segment site is not one decoded instruction");
            const bool segment_base = decoded.front().is_segment_base_instruction;
            const bool decoded_fs = segment_base &&
                (decoded.front().segment_base_operation ==
                     winand::guest::GuestSegmentBaseOperation::read_fs ||
                 decoded.front().segment_base_operation ==
                     winand::guest::GuestSegmentBaseOperation::write_fs);
            candidates.push_back({&site, segment_base ? decoded_fs : default_fs,
                                  segment_base});
        }
    };
    append_candidates(gs, false);
    append_candidates(fs_sites, true);
    std::ranges::sort(candidates, [](const Candidate& left, const Candidate& right) {
        if (left.fs != right.fs) return left.fs < right.fs;
        return left.site->address < right.site->address;
    });
    std::vector<TlsRecord> records;
    std::vector<std::pair<uint64_t,uint64_t>> ranges;
    records.reserve(candidates.size());
    ranges.reserve(candidates.size());
    std::vector<unsigned char> replacement, thunk;
    replacement.reserve(15);
    thunk.reserve(64);
    bool current_fs = false;
    uint64_t previous = 0;
    for (const auto& candidate : candidates) {
        const auto& site = *candidate.site;
        const bool is_fs = candidate.fs;
        if (is_fs != current_fs) {
            current_fs = is_fs;
            previous = 0;
        }
        if (site.size < 5 || site.size > 15 || site.address < previous) {
            std::ostringstream message;
            message << "invalid or overlapping guest TLS site at 0x" << std::hex
                    << site.address << " after 0x" << previous << " (size=" << std::dec
                    << static_cast<unsigned>(site.size) << "): " << site.instruction;
            throw std::runtime_error(message.str());
        }
        const bool mapped = std::ranges::any_of(segments, [&](const Segment& s) {
            return s.begin <= site.address && site.address + site.size <= s.end &&
                site.offset == s.offset + site.address - s.begin;
        });
        Need(mapped && std::equal(site.bytes.begin(), site.bytes.begin() + site.size,
                                  reinterpret_cast<const unsigned char*>(image.data() + site.offset)),
             "guest TLS source bytes do not match ELF");
        const uint64_t target = end + records.size() * 64;
        unsigned first = 0, second = 0, anchor = 0;
        const auto source = std::span(site.bytes.data(), site.size);
        try {
            TlsTemplate(source, site.address, target, is_fs, replacement, thunk,
                        first, second, anchor);
        } catch (const std::exception& failure) {
            std::ostringstream detail;
            detail << failure.what() << " at 0x" << std::hex << site.address << ": "
                   << site.instruction << " (bytes";
            for (const auto byte : source)
                detail << ' ' << std::setw(2) << std::setfill('0')
                       << static_cast<unsigned>(byte);
            detail << ')';
            throw std::runtime_error(detail.str());
        }
        TlsRecord record{};
        record.address=site.address; record.target=target; record.is_fs=is_fs;
        record.instruction_size=site.size;
        record.thunk_size=static_cast<uint8_t>(thunk.size());
        record.first_fixup=static_cast<uint8_t>(first);
        record.second_fixup=static_cast<uint8_t>(second);
        record.anchor_fixup=static_cast<uint8_t>(anchor);
        record.flags=static_cast<uint8_t>(kTlsRecordAnchorFlag);
        if (candidate.segment_base)
            record.flags |= kTlsRecordSegmentBaseFlag;
        std::copy(source.begin(),source.end(),record.original.begin());
        std::copy(replacement.begin(),replacement.end(),record.replacement.begin());
        std::copy(thunk.begin(),thunk.end(),record.thunk.begin());
        records.push_back(record);
        ranges.emplace_back(site.address,site.address+site.size);
        previous=site.address+site.size;
    }
    std::ranges::sort(ranges);
    for (size_t i=1;i<ranges.size();++i) Need(ranges[i-1].second<=ranges[i].first,"overlapping FS/GS sites");
    std::vector<char> payload(records.size()*sizeof(TlsRecord));
    if (!payload.empty()) std::memcpy(payload.data(),records.data(),payload.size());
    const auto source_hash=Sha256Bytes(image), translated_hash=Sha256Bytes(translated), payload_hash=Sha256Bytes(payload);
    std::vector<char> output;
    output.insert(output.end(),{'W','A','T','L','S','0','0','3'});
    const uint32_t count=static_cast<uint32_t>(records.size()), syscalls=0;
    output.insert(output.end(),reinterpret_cast<const char*>(&count),reinterpret_cast<const char*>(&count)+4);
    output.insert(output.end(),reinterpret_cast<const char*>(&syscalls),reinterpret_cast<const char*>(&syscalls)+4);
    for (const auto* hash : {&source_hash,&translated_hash,&payload_hash})
        output.insert(output.end(),reinterpret_cast<const char*>(hash->data()),reinterpret_cast<const char*>(hash->data()+hash->size()));
    output.insert(output.end(),payload.begin(),payload.end());
    return output;
}

static Bytes ReadInstructionBytes(std::string_view line, size_t &cursor);

static void AnalyzeFsDecodedLine(std::string_view line, std::span<const char> image,
                                 const std::vector<Segment>& segments, SiteMap& result,
                                 bool ignore_unsupported = false,
                                 std::vector<Site>* sequential_sites = nullptr) {
        if (line.find("%fs:") == line.npos && line.find("fs:") == line.npos) return;
        if (line.find("unknown") != line.npos) return;
        const size_t colon = line.find(':');
        if (colon == line.npos) throw std::runtime_error("cannot parse decoded FS instruction");
        const auto address_text = line.substr(0, colon);
        const auto first = address_text.find_first_not_of(" \t");
        if (first == address_text.npos) return;
        const uint64_t address = ParseHex(address_text.substr(first));
        size_t at = colon + 1;
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
        Bytes code = ReadInstructionBytes(line, at);
        const auto decoded = winand::guest::DecodeGuestCode(
            {reinterpret_cast<const uint8_t*>(code.data()), code.size()}, address);
        Need(decoded.size() == 1 && decoded[0].length == code.size() &&
             std::ranges::any_of(decoded[0].segment_accesses, [](const auto& access) {
                 return access.segment == winand::guest::SegmentRegister::fs;
             }), "LLVM FS candidate is not one decoded FS-memory instruction");
        const auto encoding = std::span(reinterpret_cast<const unsigned char*>(code.data()),code.size());
        // ART x86-64 code uses FS for TLS through ModRM-based loads. A moffs
        // absolute operand has a 64-bit literal address and can appear in the
        // compiler's inline literal pools; it is not an ART TLS slot reference.
        if (ignore_unsupported && encoding.size() == 10 && encoding[0] == 0x64 &&
            encoding[1] >= 0xa0 && encoding[1] <= 0xa3) return;
        if (!(encoding.size()==9 && encoding[0]==0x64 &&
              (encoding[1]==0x48 || encoding[1]==0x4c) && encoding[2]==0x8b &&
              (encoding[3]&0xc7)==4 && encoding[4]==0x25 &&
              encoding[5] <= winand::elf::kLastGuestFsOffset &&
              encoding[5]%8==0 && !encoding[6] && !encoding[7] && !encoding[8])) {
            if (ignore_unsupported) return;
            std::ostringstream message;
            message << "unsupported guest FS instruction at ELF virtual address 0x" << std::hex
                    << address << ":";
            for (const unsigned char byte : encoding)
                message << ' ' << std::setw(2) << std::setfill('0') << unsigned(byte);
            if (at < line.size()) message << " (" << line.substr(at) << ')';
            throw std::runtime_error(message.str());
        }
        std::optional<uint64_t> offset;
        for (const auto& segment : segments) if (address >= segment.begin && address <= segment.end &&
            encoding.size() <= segment.end-address) {
            const uint64_t file_offset=segment.offset+address-segment.begin;
            Need(file_offset<=image.size() && encoding.size()<=image.size()-file_offset &&
                 std::equal(code.begin(),code.end(),image.begin()+file_offset),
                 "FS decoder bytes differ from ELF");
            offset=file_offset; break;
        }
        Need(offset.has_value(),"FS instruction outside executable ELF");
        Site site = MakeSite(address, *offset, code);
        if (sequential_sites) {
            Need(sequential_sites->empty() || sequential_sites->back().address < address,
                 "decoded ODEX FS sites are not in address order");
            sequential_sites->push_back(std::move(site));
        } else {
            auto [it,inserted]=result.emplace(address,site);
            Need(inserted || (it->second.size == site.size &&
                 std::equal(it->second.bytes.begin(), it->second.bytes.begin() + site.size,
                            site.bytes.begin())),"conflicting decoded FS instruction");
        }
}

static std::vector<Site> AnalyzeFs(std::string_view text, std::span<const char> image,
                                   const std::vector<Segment>& segments) {
    SiteMap result;
    size_t cursor = 0;
    while (cursor < text.size()) {
        const size_t newline = text.find('\n', cursor);
        const auto line = text.substr(cursor, newline == text.npos ? text.size() - cursor : newline - cursor);
        cursor = newline == text.npos ? text.size() : newline + 1;
        AnalyzeFsDecodedLine(line, image, segments, result);
    }
    std::vector<Site> sites;
    sites.reserve(result.size());
    for (auto& [_,site] : result) sites.push_back(std::move(site));
    std::ranges::sort(sites, {}, &Site::address);
    return sites;
}

static std::vector<std::pair<uint64_t, uint64_t>> ReadOatdumpCodeRanges(
    std::istream& dump, std::span<const char> image, const std::vector<Segment>& segments);

static void PrepareAot(const fs::path& elf, std::wstring decoder, const fs::path& oatdump) {
    winand::PackageFile file(elf);
    const auto image=file.bytes();
    const auto segments=ExecutableSegments(image);
    Need(SetEnvironmentVariableW(L"WINAND_LLVM_OBJDUMP",decoder.c_str())!=0,
         "cannot set native AOT decoder");
    wchar_t temporary[MAX_PATH]{};
    Need(GetTempFileNameW(fs::temp_directory_path().c_str(),L"WAT",0,temporary)!=0,
         "cannot create AOT decoder snapshot");
    const fs::path snapshot=fs::path(temporary).wstring()+L".so";
    struct SnapshotCleanup {
        fs::path path;
        fs::path reservation;
        ~SnapshotCleanup() {
            std::error_code ignored;
            fs::remove(path, ignored);
            fs::remove(reservation, ignored);
        }
    } snapshot_cleanup{snapshot, temporary};
    const auto decoder_image=DecoderSnapshot(image);
    WriteAtomic(snapshot,decoder_image);
    const bool boot_oat = elf.extension() == L".oat";
    const bool oat_elf = elf.extension() == L".odex" || boot_oat;
    std::pair<std::vector<Site>, std::vector<Site>> analysis;
    std::vector<Site> oat_fs_sites;
    std::string output;
    if (oat_elf) {
        SiteMap syscalls, fs_map;
        syscalls.reserve(1024);
        fs_map.reserve(1024);
        analysis.first.reserve(65536);
        oat_fs_sites.reserve(1024);
        Need(!oatdump.empty(), "Android OAT planning requires method-bounded oatdump output");
        std::ifstream dump(oatdump, std::ios::binary);
        Need(static_cast<bool>(dump), "cannot open oatdump method-range output");
        const auto ranges = ReadOatdumpCodeRanges(dump, image, segments);
        Need(!ranges.empty() || boot_oat, "oatdump did not report compiled method code ranges");
        size_t range_index = 0;
        if (!ranges.empty()) Run(decoder, {L"-D", L"-j", L".text", snapshot.wstring()},
            [&](std::string_view line) {
                const auto colon = line.find(':');
                if (colon == line.npos) return;
                auto address_text = line.substr(0, colon);
                const auto first = address_text.find_first_not_of(" \t");
                if (first == address_text.npos) return;
                address_text.remove_prefix(first);
                if (address_text.starts_with("0x") || address_text.starts_with("0X"))
                    address_text.remove_prefix(2);
                if (address_text.empty() || !std::all_of(address_text.begin(), address_text.end(),
                        [](unsigned char ch) { return std::isxdigit(ch) != 0; })) return;
                uint64_t address = 0;
                const auto [end, error] = std::from_chars(address_text.data(),
                    address_text.data() + address_text.size(), address, 16);
                if (error != std::errc{} || end != address_text.data() + address_text.size()) return;
                while (range_index < ranges.size() && ranges[range_index].second <= address)
                    ++range_index;
                if (range_index == ranges.size() || address < ranges[range_index].first ||
                    address >= ranges[range_index].second) return;
                AnalyzeDecodedLine(line, image, segments, decoder, snapshot, fs_map, syscalls,
                                   &analysis.first);
                AnalyzeFsDecodedLine(line, image, segments, fs_map, true, &oat_fs_sites);
            });
        analysis.second.reserve(syscalls.size());
        for (auto& [_, site] : syscalls) analysis.second.push_back(std::move(site));
        std::ranges::sort(analysis.second, {}, &Site::address);
        std::ranges::sort(analysis.first, {}, &Site::address);
        std::ranges::sort(oat_fs_sites, {}, &Site::address);
    } else {
        output = Run(decoder, {L"-d", snapshot.wstring()}, {},
                     elf.filename()==L"libart.so");
        analysis = Analyze(output, image, segments, decoder, snapshot,
                           elf.filename()==L"libart.so");
    }
    auto& gs_sites = analysis.first;
    [[maybe_unused]] auto& unused_syscalls = analysis.second;
    auto fs_sites = oat_elf ? std::move(oat_fs_sites) : AnalyzeFs(output,image,segments);
    if (oat_elf) std::cerr << "ART OAT TLS candidates: " << gs_sites.size() + fs_sites.size() << '\n';
    const auto syscall_result=winand::cli::PrepareApkSyscalls(image,{});
    const std::span<const char> translated=syscall_result.executable.empty() ?
        std::span<const char>(image) : std::span<const char>(syscall_result.executable);
    const auto tls=PackAotTls(image,gs_sites,fs_sites,translated);
    const fs::path syscalls_path=elf.wstring()+L".winand-syscalls.bin";
    const fs::path syscall_image=elf.wstring()+L".winand-syscalls.elf";
    const fs::path tls_path=elf.wstring()+L".winand-tls.bin";
    if (syscall_result.plan.empty()) {
        std::error_code ignored; fs::remove(syscalls_path,ignored); fs::remove(syscall_image,ignored);
    } else {
        WriteAtomic(syscall_image,syscall_result.executable);
        WriteAtomic(syscalls_path,syscall_result.plan);
    }
    WriteAtomic(tls_path,tls);
    for (const wchar_t* suffix : {L".winand-gs.json",L".winand-fs.json",L".winand-tls.json",
                                   L".winand-syscalls.json",L".winand-fips.json"}) {
        std::error_code ignored; fs::remove(elf.wstring()+suffix,ignored);
    }
}

static std::optional<std::array<uint64_t,5>> ReadFipsSymbols(std::span<const char> image) {
    const uint64_t shoff=ReadLE(image,40,8), shsize=ReadLE(image,58,2), shnum=ReadLE(image,60,2);
    if (!shnum || !shoff) return {};
    Need(shsize==64 && shoff<=image.size() && shnum<=(image.size()-shoff)/shsize,
         "invalid ELF section headers");
    struct Section { uint32_t type; uint64_t offset,size; uint32_t link; uint64_t entsize; };
    std::vector<Section> sections;
    sections.reserve(static_cast<size_t>(shnum));
    for (uint64_t i=0;i<shnum;++i) {
        const size_t p=static_cast<size_t>(shoff+i*shsize);
        sections.push_back({static_cast<uint32_t>(ReadLE(image,p+4,4)),ReadLE(image,p+24,8),
            ReadLE(image,p+32,8),static_cast<uint32_t>(ReadLE(image,p+40,4)),ReadLE(image,p+56,8)});
    }
    constexpr std::array<std::string_view,5> names{"BORINGSSL_bcm_text_start","BORINGSSL_bcm_text_end",
        "BORINGSSL_bcm_text_hash","BORINGSSL_bcm_rodata_start","BORINGSSL_bcm_rodata_end"};
    std::array<uint64_t,5> values{};
    std::array<bool,5> found{};
    std::optional<std::pair<uint64_t,uint64_t>> accessor;
    for (const auto& section:sections) {
        if (section.type!=2 && section.type!=11) continue;
        Need(section.entsize==24 && section.size%24==0 && section.offset<=image.size() &&
             section.size<=image.size()-section.offset && section.link<sections.size() &&
             sections[section.link].type==3,"invalid ELF symbol table");
        const auto& strings=sections[section.link];
        Need(strings.offset<=image.size() && strings.size<=image.size()-strings.offset,
             "invalid ELF symbol strings");
        for (uint64_t pos=0;pos<section.size;pos+=24) {
            const size_t p=static_cast<size_t>(section.offset+pos);
            const uint32_t name_offset=static_cast<uint32_t>(ReadLE(image,p,4));
            const uint8_t info=static_cast<uint8_t>(ReadLE(image,p+4,1));
            const uint16_t index=static_cast<uint16_t>(ReadLE(image,p+6,2));
            const uint64_t address=ReadLE(image,p+8,8), extent=ReadLE(image,p+16,8);
            Need(name_offset<strings.size,"invalid ELF symbol name offset");
            const size_t start=static_cast<size_t>(strings.offset+name_offset);
            const size_t limit=static_cast<size_t>(strings.offset+strings.size);
            const size_t end=static_cast<size_t>(std::find(image.begin()+start,image.begin()+limit,'\0')-image.begin());
            Need(end<limit,"unterminated ELF symbol name");
            if (!index) continue;
            const std::string_view name(image.data()+start,end-start);
            if (name=="FIPS_module_hash" && (info&15)==2) {
                if (accessor && *accessor!=std::pair{address,extent})
                    throw std::runtime_error("ambiguous BoringCrypto digest accessor");
                accessor=std::pair{address,extent};
            }
            for (size_t n=0;n<names.size();++n) if (name==names[n]) {
                Need(n!=2 || extent==0 || extent==32,"unsupported BoringCrypto digest size");
                if (found[n] && values[n]!=address) throw std::runtime_error("ambiguous BoringCrypto symbol");
                values[n]=address; found[n]=true;
            }
        }
    }
    if (!found[2] && accessor && accessor->second==8) {
        const auto range=winand::elf::FipsFileRange(image,accessor->first,8,true);
        const auto* p=reinterpret_cast<const unsigned char*>(image.data()+range.offset);
        if (p[0]==0x48 && p[1]==0x8d && p[2]==0x05 && p[7]==0xc3) {
            int32_t displacement{}; std::memcpy(&displacement,p+3,4);
            values[2]=accessor->first+7+displacement; found[2]=true;
        }
    }
    if (!found[0] || !found[1] || !found[2]) return {};
    if (found[3] != found[4])
        throw std::runtime_error("Incomplete BoringCrypto rodata symbols");
    return values;
}

static bool SameMappedImage(std::span<const char> source, std::span<const char> symbols) {
    if (source.size() < 64 || symbols.size() < 64 ||
        std::memcmp(source.data(), "\x7f" "ELF\x02\x01\x01", 7) ||
        std::memcmp(symbols.data(), "\x7f" "ELF\x02\x01\x01", 7) ||
        ReadLE(source, 16, 2) != 3 || ReadLE(symbols, 16, 2) != 3 ||
        ReadLE(source, 18, 2) != 62 || ReadLE(symbols, 18, 2) != 62)
        return false;
    const auto source_offset = ReadLE(source, 32, 8), symbols_offset = ReadLE(symbols, 32, 8);
    const auto source_stride = ReadLE(source, 54, 2), symbols_stride = ReadLE(symbols, 54, 2);
    const auto source_count = ReadLE(source, 56, 2), symbols_count = ReadLE(symbols, 56, 2);
    if (source_stride != 56 || symbols_stride != 56 || source_offset > source.size() ||
        symbols_offset > symbols.size() || source_count > (source.size() - source_offset) / source_stride ||
        symbols_count > (symbols.size() - symbols_offset) / symbols_stride)
        return false;
    std::vector<std::array<uint64_t, 6>> source_loads, symbols_loads;
    const auto collect = [](std::span<const char> image, uint64_t offset, uint64_t count,
                            std::vector<std::array<uint64_t, 6>> &loads) {
        for (uint64_t index = 0; index < count; ++index) {
            const size_t header = static_cast<size_t>(offset + index * 56);
            if (ReadLE(image, header, 4) != 1)
                continue;
            loads.push_back({ReadLE(image, header + 4, 4), ReadLE(image, header + 8, 8),
                             ReadLE(image, header + 16, 8), ReadLE(image, header + 32, 8),
                             ReadLE(image, header + 40, 8), ReadLE(image, header + 48, 8)});
        }
    };
    collect(source, source_offset, source_count, source_loads);
    collect(symbols, symbols_offset, symbols_count, symbols_loads);
    if (source_loads.empty() || source_loads.size() != symbols_loads.size())
        return false;
    for (size_t index = 0; index < source_loads.size(); ++index) {
        const auto [source_flags, source_file_offset, source_address, source_file_size, source_memory_size,
                    source_alignment] = source_loads[index];
        const auto [symbol_flags, symbol_file_offset, symbol_address, symbol_file_size, symbol_memory_size,
                    symbol_alignment] = symbols_loads[index];
        if (source_flags != symbol_flags || source_file_offset != symbol_file_offset ||
            source_address != symbol_address || source_file_size != symbol_file_size ||
            source_memory_size != symbol_memory_size || source_alignment != symbol_alignment ||
            source_file_offset > source.size() || source_file_size > source.size() - source_file_offset ||
            symbol_file_offset > symbols.size() || symbol_file_size > symbols.size() - symbol_file_offset)
            return false;
        for (uint64_t byte = 0; byte < source_file_size; ++byte) {
            const uint64_t file_offset = source_file_offset + byte;
            if ((file_offset >= 40 && file_offset < 48) || (file_offset >= 58 && file_offset < 64))
                continue;
            if (source[static_cast<size_t>(file_offset)] != symbols[static_cast<size_t>(file_offset)])
                return false;
        }
    }
    return true;
}

static std::array<unsigned char,32> ParseHash(std::span<const char> bytes,size_t offset) {
    Need(offset<=bytes.size() && 32<=bytes.size()-offset,"truncated AOT digest");
    std::array<unsigned char,32> result{};
    std::memcpy(result.data(),bytes.data()+offset,result.size());
    return result;
}

struct FusedSite {
    uint64_t address, offset;
    uint32_t number;
};

static std::vector<FusedSite> ReadFusedSites(const fs::path& elf, std::span<const char> image,
                                             std::span<const char> translated) {
    fs::path plan_path=elf.wstring()+L".winand-syscalls.bin";
    if (!fs::exists(plan_path)) return {};
    winand::PackageFile plan_file(plan_path);
    const auto plan=plan_file.bytes();
    constexpr size_t header=120, record_size=24;
    Need(plan.size()>=header && std::memcmp(plan.data(),"WASYSP01",8)==0,
         "invalid binary syscall plan for BoringCrypto");
    uint32_t version{}, flags{}, standalone{}, fused{};
    std::memcpy(&version,plan.data()+8,4); std::memcpy(&flags,plan.data()+12,4);
    std::memcpy(&standalone,plan.data()+16,4); std::memcpy(&fused,plan.data()+20,4);
    const size_t total=static_cast<size_t>(standalone)+fused;
    Need(version==1 && (flags&~1u)==0 && standalone<=1000000 && fused<=1000000 &&
         plan.size()==header+total*record_size && translated.size()==image.size() &&
         std::memcmp(plan.data()+24,Sha256Bytes(image).data(),32)==0 &&
         std::memcmp(plan.data()+88,Sha256Bytes(translated).data(),32)==0,
         "binary syscall plan does not match BoringCrypto images");
    std::vector<FusedSite> result;
    result.reserve(fused);
    uint64_t previous=0;
    uint32_t found_fused=0;
    for (size_t i=0;i<total;++i) {
        const auto* record=reinterpret_cast<const unsigned char*>(plan.data()+header+i*record_size);
        uint64_t address{}, offset{}; uint32_t number{}; uint16_t reserved{};
        std::memcpy(&address,record,8); std::memcpy(&offset,record+8,8);
        std::memcpy(&number,record+16,4); std::memcpy(&reserved,record+22,2);
        const bool is_fused=record[20]!=0;
        Need(record[20]<=1 && record[21]==(is_fused?7:2) && !reserved &&
             (!i || address>previous) && offset<=image.size() &&
             (is_fused?7u:2u)<=image.size()-offset,
             "invalid binary syscall record for BoringCrypto");
        previous=address;
        const auto* original=reinterpret_cast<const unsigned char*>(image.data()+offset);
        const auto* output=reinterpret_cast<const unsigned char*>(translated.data()+offset);
        if (is_fused) {
            uint32_t immediate{}; std::memcpy(&immediate,original+1,4);
            Need(original[0]==0xb8 && immediate==number && original[5]==0x0f && original[6]==0x05 &&
                 std::memcmp(original,output,5)==0 && output[5]==0x0f && output[6]==0x0b,
                 "fused BoringCrypto syscall bytes do not match its binary plan");
            result.push_back({address,offset,number});
            ++found_fused;
        } else {
            Need(number==0 && original[0]==0x0f && original[1]==0x05 &&
                 output[0]==0x0f && output[1]==0x0b,
                 "standalone BoringCrypto syscall bytes do not match its binary plan");
        }
    }
    Need(found_fused==fused,"binary syscall fused count mismatch for BoringCrypto");
    return result;
}

static std::vector<char> DirectCallImage(std::span<const char> image, std::span<const char> translated,
                                         std::span<const FusedSite> fused, size_t tls_count) {
    const uint64_t end=MappedImageEnd(image);
    Need(tls_count<=(UINT64_MAX-end)/64,"guest TLS thunk area overflow");
    const uint64_t syscall_area=end+tls_count*64;
    return winand::elf::ProjectFusedSyscallCalls(image, translated, fused, syscall_area);
}

static void PrepareFips(const fs::path& elf, const fs::path &layout_path = {},
                        const fs::path &symbols_elf_path = {}, std::wstring_view symbols_zip_url = {},
                        std::string_view symbols_library_path = {}) {
    winand::PackageFile file(elf);
    const auto image=file.bytes();
    std::array<uint64_t,5> symbols{};
    if (!layout_path.empty()) {
        winand::PackageFile layout_file(layout_path);
        const auto layout=layout_file.bytes();
        Need(layout.size()==80 && std::memcmp(layout.data(),"WALAY001",8)==0 &&
             std::memcmp(layout.data()+8,Sha256Bytes(image).data(),32)==0,
             "binary BoringCrypto layout does not match original ELF");
        std::memcpy(symbols.data(),layout.data()+40,40);
        Need(symbols[0]&&symbols[1]&&symbols[2],"binary BoringCrypto layout lacks required symbols");
        Need((symbols[3]==0)==(symbols[4]==0),"incomplete BoringCrypto rodata range");
    } else {
        const auto discovered=ReadFipsSymbols(image);
        if (discovered) {
            symbols=*discovered;
        } else {
            std::vector<char> downloaded_symbols;
            std::vector<char> symbol_file_bytes;
            std::span<const char> symbol_image;
            if (!symbols_elf_path.empty()) {
                winand::PackageFile symbol_file(symbols_elf_path);
                const auto bytes = symbol_file.bytes();
                symbol_file_bytes.assign(bytes.begin(), bytes.end());
                symbol_image = symbol_file_bytes;
            } else if (!symbols_zip_url.empty()) {
                downloaded_symbols = FetchAospSymbolElf(symbols_zip_url, symbols_library_path);
                symbol_image = downloaded_symbols;
            }
            Need(!symbol_image.empty(),
                 "BoringCrypto linker symbols unavailable; provide matching AOSP symbols or a binary layout");
            Need(SameMappedImage(image, symbol_image),
                 "unstripped BoringCrypto symbols do not match the staged ELF loadable image");
            const auto external = ReadFipsSymbols(symbol_image);
            Need(external.has_value(), "matching unstripped ELF has no complete BoringCrypto symbol layout");
            symbols=*external;
        }
    }
    Need(symbols[1]>symbols[0],"invalid BoringCrypto text range");
    std::vector<winand::elf::FipsRange> protected_ranges{
        winand::elf::FipsFileRange(image,symbols[0],symbols[1]-symbols[0],true)};
    if (symbols[3]) protected_ranges.push_back(winand::elf::FipsFileRange(image,symbols[3],symbols[4]-symbols[3]));
    const auto hash_range=winand::elf::FipsFileRange(image,symbols[2],32);
    const auto overlap=[](auto a,auto b){return a.offset<b.offset+b.size && b.offset<a.offset+a.size;};
    for (const auto range:protected_ranges) {
        Need(!overlap(range,hash_range),"BoringCrypto hash overlaps protected range");
    }
    if (protected_ranges.size()==2) Need(!overlap(protected_ranges[0],protected_ranges[1]),
        "overlapping BoringCrypto protected ranges");
    std::array<unsigned char,32> before{};
    std::memcpy(before.data(),image.data()+hash_range.offset,before.size());
    Need(winand::elf::BoringCryptoHmac(image,protected_ranges)==before,
         "original BoringCrypto integrity hash does not match; refusing preparation");

    fs::path tls_path=elf.wstring()+L".winand-tls.bin";
    winand::PackageFile tls_file(tls_path);
    const auto tls=tls_file.bytes();
    Need(tls.size()>=112 && std::memcmp(tls.data(),"WATLS003",8)==0 &&
         std::memcmp(tls.data()+16,Sha256Bytes(image).data(),32)==0,
         "missing or stale packed TLS plan for BoringCrypto");
    uint32_t count{}; std::memcpy(&count,tls.data()+8,4);
    Need(tls.size()==112+static_cast<size_t>(count)*sizeof(TlsRecord),"invalid packed TLS plan size");
    const auto tls_payload=std::span(tls.data()+112,tls.size()-112);
    Need(ParseHash(tls,80)==Sha256Bytes(tls_payload),"packed TLS payload digest mismatch");
    std::vector<char> syscall_image(image.begin(),image.end());
    fs::path syscalls=elf.wstring()+L".winand-syscalls.elf";
    if (fs::exists(syscalls)) {
        winand::PackageFile translated(syscalls);
        Need(translated.bytes().size()==image.size() &&
             std::memcmp(tls.data()+48,Sha256Bytes(translated.bytes()).data(),32)==0,
             "translated syscall image digest mismatch");
        syscall_image.assign(translated.bytes().begin(),translated.bytes().end());
    } else Need(std::memcmp(tls.data()+48,Sha256Bytes(image).data(),32)==0,
                "unexpected translated syscall digest without syscall image");
    const auto fused=ReadFusedSites(elf,image,syscall_image);
    auto executable=DirectCallImage(image,syscall_image,fused,count);
    std::vector<char> hardware_fs_executable=executable;
    for (uint32_t i=0;i<count;++i) {
        TlsRecord record{};
        std::memcpy(&record,tls.data()+112+static_cast<size_t>(i)*sizeof(TlsRecord),sizeof(record));
        Need(record.is_fs<=1 && record.instruction_size && record.instruction_size<=15,
             "invalid TLS record in BoringCrypto plan");
        const auto source=winand::elf::FipsFileRange(image,record.address,record.instruction_size,true);
        Need(std::memcmp(image.data()+source.offset,record.original.data(),record.instruction_size)==0 &&
             std::memcmp(syscall_image.data()+source.offset,record.original.data(),record.instruction_size)==0 &&
             std::memcmp(executable.data()+source.offset,record.original.data(),record.instruction_size)==0,
             "stale TLS source bytes in BoringCrypto plan");
        std::memcpy(executable.data()+source.offset,record.replacement.data(),record.instruction_size);
        if (!record.is_fs)
            std::memcpy(hardware_fs_executable.data()+source.offset,record.replacement.data(),record.instruction_size);
    }
    const auto after=winand::elf::BoringCryptoHmac(executable,protected_ranges);
    const auto after_hardware_fs=winand::elf::BoringCryptoHmac(hardware_fs_executable,protected_ranges);
    std::vector<char> output;
    output.insert(output.end(),{'W','A','F','I','P','S','0','2'});
    const uint32_t version=2,flags=symbols[3]?1:0;
    output.insert(output.end(),reinterpret_cast<const char*>(&version),reinterpret_cast<const char*>(&version)+4);
    output.insert(output.end(),reinterpret_cast<const char*>(&flags),reinterpret_cast<const char*>(&flags)+4);
    const auto source_hash=Sha256Bytes(image);
    output.insert(output.end(),reinterpret_cast<const char*>(source_hash.data()),reinterpret_cast<const char*>(source_hash.data()+32));
    output.insert(output.end(),reinterpret_cast<const char*>(symbols.data()),reinterpret_cast<const char*>(symbols.data()+5));
    output.insert(output.end(),reinterpret_cast<const char*>(before.data()),reinterpret_cast<const char*>(before.data()+32));
    output.insert(output.end(),reinterpret_cast<const char*>(after.data()),reinterpret_cast<const char*>(after.data()+32));
    output.insert(output.end(),reinterpret_cast<const char*>(after_hardware_fs.data()),
                  reinterpret_cast<const char*>(after_hardware_fs.data()+32));
    WriteAtomic(elf.wstring()+L".winand-fips.bin",output);
}

static uint64_t ParseHex(std::string_view s) {
    if (s.starts_with("0x") || s.starts_with("0X"))
        s.remove_prefix(2);
    uint64_t v{};
    auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (ec != std::errc{} || end != s.data() + s.size())
        throw std::runtime_error("invalid address in LLVM disassembly: " + std::string(s));
    return v;
}

static Bytes ReadInstructionBytes(std::string_view line, size_t &cursor) {
    Bytes bytes;
    while (cursor < line.size()) {
        while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t'))
            ++cursor;
        const size_t token_start = cursor;
        while (cursor < line.size() && line[cursor] != ' ' && line[cursor] != '\t')
            ++cursor;
        const auto token = line.substr(token_start, cursor - token_start);
        if (token.empty() || token.size() % 2 != 0 || (token.size() != 2 && !bytes.empty()) ||
            !std::all_of(token.begin(), token.end(), [](unsigned char ch) {
                return std::isxdigit(ch) != 0;
            })) {
            cursor = token_start;
            break;
        }
        for (size_t index = 0; index < token.size(); index += 2) {
            unsigned value{};
            const auto [end, error] = std::from_chars(token.data() + index,
                token.data() + index + 2, value, 16);
            if (error != std::errc{} || end != token.data() + index + 2) {
                cursor = token_start;
                return {};
            }
            bytes.push_back(static_cast<char>(value));
        }
        if (token.size() != 2) break;
    }
    return bytes;
}

static Site CorrectNterpInstruction(const std::wstring &decoder, const fs::path &snapshot, uint64_t address,
                                    std::span<const char> encoding) {
    std::wostringstream start, stop;
    start << L"0x" << std::hex << (address + 2);
    stop << L"0x" << std::hex << (address + encoding.size());
    const auto output =
        Run(decoder, {L"-d", L"--start-address=" + start.str(), L"--stop-address=" + stop.str(), snapshot.wstring()},
            {}, false, true);
    size_t cursor = 0;
    while (cursor < output.size()) {
        const size_t end = output.find('\n', cursor);
        const std::string_view line(output.data() + cursor, (end == output.npos ? output.size() : end) - cursor);
        cursor = end == output.npos ? output.size() : end + 1;
        const size_t colon = line.find(':');
        if (colon == line.npos)
            continue;
        auto address_text = line.substr(0, colon);
        const size_t first = address_text.find_first_not_of(" \t");
        if (first == address_text.npos)
            continue;
        if (!std::all_of(address_text.begin() + static_cast<std::ptrdiff_t>(first), address_text.end(),
                         [](unsigned char ch) { return std::isxdigit(ch) != 0; }))
            continue;
        const uint64_t decoded_address = ParseHex(address_text.substr(first));
        size_t p = colon + 1;
        Bytes bytes = ReadInstructionBytes(line, p);
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t'))
            ++p;
        std::string instruction(line.substr(p));
        while (!instruction.empty() && std::isspace(static_cast<unsigned char>(instruction.back())))
            instruction.pop_back();
        if (decoded_address != address + 2 || bytes.size() != encoding.size() - 2 ||
            !std::equal(bytes.begin(), bytes.end(), encoding.begin() + 2))
            continue;
        if (instruction.find("%gs:") != std::string::npos)
            return MakeSite(decoded_address, 0, bytes, std::move(instruction));
        // Nterp's generated interpreter has byte sequences embedded in its
        // executable tables. LLVM can begin decoding two bytes into a GS
        // absolute load, interpreting the 0x65 0x48 prefixes as part of a
        // preceding instruction. The caller only submits this form after it
        // finds those exact prefixes inside a decoded instruction.
        if (encoding.size() == 9 && static_cast<uint8_t>(encoding[0]) == 0x65 &&
            (static_cast<uint8_t>(encoding[1]) == 0x48 ||
             static_cast<uint8_t>(encoding[1]) == 0x4c) &&
            static_cast<uint8_t>(encoding[2]) == 0x8b &&
            (static_cast<uint8_t>(encoding[3]) & 0xc7) == 0x04 &&
            static_cast<uint8_t>(encoding[4]) == 0x25) {
            return MakeSite(address, 0,
                std::span(reinterpret_cast<const char*>(encoding.data()), encoding.size()),
                "%gs:" + instruction);
        }
    }
    std::ostringstream failure;
    failure << "cannot confirm nterp GS load instruction boundary at 0x" << std::hex << address
            << " for bytes";
    for (const unsigned char byte : encoding)
        failure << ' ' << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
    failure << "; decoder output: " << output;
    throw std::runtime_error(failure.str());
}

static void AnalyzeDecodedLine(std::string_view line, std::span<const char> image,
                               const std::vector<Segment>& segments,
                               const std::wstring& decoder, const fs::path& snapshot,
                               SiteMap& gs, SiteMap& syscalls,
                               std::vector<Site>* sequential_sites) {
    const bool segment_base_candidate = HasSegmentBaseMnemonic(line);
    if (line.find("%gs:") == line.npos && line.find("gs:") == line.npos &&
        !line.ends_with("syscall") && !segment_base_candidate) return;
        size_t c = line.find(':');
        if (c == line.npos) return;
        size_t p = c + 1;
        std::string addrstr(line.substr(0, c));
        auto a0 = addrstr.find_first_not_of(" \t");
        if (a0 == addrstr.npos) return;
        uint64_t address = ParseHex(std::string_view(addrstr).substr(a0));
        Bytes code = ReadInstructionBytes(line, p);
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t'))
            ++p;
        std::string instruction(line.substr(p));
        while (!instruction.empty() && std::isspace((unsigned char)instruction.back()))
            instruction.pop_back();
        bool syscall = instruction == "syscall";
        const bool segment_base_instruction = HasSegmentBaseMnemonic(instruction);
        if (!syscall && instruction.find("%gs:") == std::string::npos &&
            instruction.find("gs:") == std::string::npos && !segment_base_instruction) return;
        // ART's GS TLS operands are explicit absolute displacements. OAT
        // methods may also end in inline relative-branch tables; starting a
        // disassembly at one of those table entries can decode the byte pair
        // 65 ad (or another GS-prefixed string opcode) as a short LODS/MOVS
        // instruction. It is data, not a TLS access, and cannot be rewritten
        // by the fixed-width TLS thunk format.
        if (sequential_sites && !syscall && !segment_base_instruction && code.size() == 2 &&
            static_cast<uint8_t>(code[0]) == 0x65 &&
            static_cast<uint8_t>(code[1]) >= 0xa4 &&
            static_cast<uint8_t>(code[1]) <= 0xaf) return;
        // Method ranges can contain inline literal pools. A real ART GS slot
        // encoding begins with the GS prefix; decoder output that reaches GS
        // after an unrelated segment override is a data-byte interpretation.
        if (sequential_sites && !syscall && !segment_base_instruction &&
            (code.empty() || uint8_t(code[0]) != 0x65)) return;
        if (syscall && (code.size() != 2 || uint8_t(code[0]) != 0x0f || uint8_t(code[1]) != 0x05))
            throw std::runtime_error("unsupported decoded syscall encoding");
        if (code.size() >= 5 && uint8_t(code[0]) == 0x67 && uint8_t(code[1]) == 0xf0 &&
            uint8_t(code[2]) == 0x65 && uint8_t(code[3]) == 0x48 && uint8_t(code[4]) == 0x8b) {
            auto corrected = CorrectNterpInstruction(decoder, snapshot, address, code);
            address = corrected.address;
            code.assign(reinterpret_cast<const char*>(corrected.bytes.data()),
                        reinterpret_cast<const char*>(corrected.bytes.data() + corrected.size));
            instruction = std::move(corrected.instruction);
        }
        const auto decoded = winand::guest::DecodeGuestCode(
            {reinterpret_cast<const uint8_t*>(code.data()), code.size()}, address);
        Need(decoded.size() == 1 && decoded[0].length == code.size(),
             "LLVM guest-sensitive candidate is not one decoded instruction");
        Need(decoded[0].is_syscall == syscall,
             "LLVM syscall text does not match decoded instruction bytes");
        syscall = decoded[0].is_syscall;
        const bool segment_base = decoded[0].is_segment_base_instruction;
        const bool gs_memory_access = std::ranges::any_of(decoded[0].segment_accesses,
            [](const auto& access) { return access.segment == winand::guest::SegmentRegister::gs; });
        if (!syscall && !gs_memory_access && !segment_base) return;
        std::optional<uint64_t> fileoff;
        for (const auto &s : segments)
            if (address >= s.begin && address <= s.end && code.size() <= s.end - address) {
                const uint64_t off = s.offset + address - s.begin;
                Need(off <= image.size() && code.size() <= image.size() - off, "decoded instruction exceeds ELF file");
                if (!std::equal(code.begin(), code.end(), image.begin() + off)) {
                    std::ostringstream message;
                    message << "decoder bytes differ from ELF at 0x" << std::hex << address << " (file offset 0x"
                            << off << "): decoded";
                    for (const unsigned char byte : code)
                        message << ' ' << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byte);
                    message << ", ELF";
                    for (size_t i = 0; i < std::min(code.size(), image.size() - off); ++i)
                        message << ' ' << std::setw(2) << std::setfill('0')
                                << static_cast<unsigned>(static_cast<unsigned char>(image[off + i]));
                    throw std::runtime_error(message.str());
                }
                fileoff = off;
                break;
            }
        Need(fileoff.has_value(), "decoded instruction outside executable ELF");
        Site site = MakeSite(address, *fileoff, code, std::move(instruction));
        if (sequential_sites && !syscall) {
            if (!sequential_sites->empty() && sequential_sites->back().address >= address) {
                Need(sequential_sites->back().address == address &&
                     sequential_sites->back().offset == site.offset &&
                     sequential_sites->back().size == site.size &&
                     std::equal(sequential_sites->back().bytes.begin(),
                                sequential_sites->back().bytes.begin() + site.size,
                                site.bytes.begin()),
                     "conflicting or unordered ODEX GS instruction");
                return;
            }
            sequential_sites->push_back(std::move(site));
            return;
        }
        auto &table = syscall ? syscalls : gs;
        auto [it, inserted] = table.emplace(address, site);
        if (!inserted && (it->second.offset != site.offset || it->second.size != site.size ||
            !std::equal(it->second.bytes.begin(), it->second.bytes.begin() + site.size,
                        site.bytes.begin())))
            throw std::runtime_error("conflicting decoded instructions");
}

static std::vector<std::pair<uint64_t, uint64_t>> ReadOatdumpCodeRanges(
    std::istream& dump, std::span<const char> image, const std::vector<Segment>& segments) {
    std::vector<uint64_t> code_offsets;
    std::string storage;
    while (std::getline(dump, storage)) {
        const std::string_view line(storage);
        const auto offset_label = line.find("\"offset\":\"0x");
        if (offset_label == line.npos) continue;
        const auto begin = offset_label + std::string_view("\"offset\":\"0x").size();
        const auto end = line.find('"', begin);
        Need(end != line.npos && end != begin, "invalid oatdump JSON code offset");
        uint64_t code_address = 0;
        const auto [parsed_end, parse_error] = std::from_chars(
            line.data() + begin, line.data() + end, code_address, 16);
        Need(parse_error == std::errc{} && parsed_end == line.data() + end,
             "invalid oatdump JSON code offset");
        if (code_address) code_offsets.push_back(code_address);
    }
    Need(dump.eof(), "failed while reading oatdump method ranges");
    std::ranges::sort(code_offsets);
    code_offsets.erase(std::unique(code_offsets.begin(), code_offsets.end()), code_offsets.end());
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    ranges.reserve(code_offsets.size());
    for (size_t index = 0; index < code_offsets.size(); ++index) {
        const auto begin = code_offsets[index];
        const Segment* code_segment = nullptr;
        for (const auto& segment : segments) {
            if (begin >= segment.begin && begin < segment.end) {
                code_segment = &segment;
                break;
            }
        }
        Need(code_segment != nullptr, "oatdump method code is outside executable ELF segments");
        const auto code_file_offset = code_segment->offset + begin - code_segment->begin;
        Need(code_file_offset >= sizeof(uint32_t) && code_file_offset <= image.size(),
             "invalid OAT method header location");
        const auto header_offset = static_cast<size_t>(code_file_offset - sizeof(uint32_t));
        const auto code_info_offset = ReadLE(image, header_offset, sizeof(uint32_t));
        Need(code_info_offset >= sizeof(uint32_t) && code_info_offset <= code_file_offset,
             "invalid OAT method CodeInfo offset");
        const auto info_offset = static_cast<size_t>(code_file_offset - code_info_offset);
        auto read_bits = [&](size_t& cursor, unsigned count) -> uint32_t {
            Need(count <= 32 && cursor <= (image.size() - info_offset) * 8 &&
                 count <= (image.size() - info_offset) * 8 - cursor,
                 "truncated OAT CodeInfo header");
            uint32_t value = 0;
            for (unsigned bit = 0; bit < count; ++bit) {
                const auto byte = static_cast<unsigned char>(image[info_offset + (cursor + bit) / 8]);
                value |= ((byte >> ((cursor + bit) % 8)) & 1u) << bit;
            }
            cursor += count;
            return value;
        };
        size_t bit_cursor = 0;
        std::array<uint32_t, 7> header{};
        for (auto& value : header) value = read_bits(bit_cursor, 4);
        for (auto& value : header) {
            if (value <= 11) continue;
            value = read_bits(bit_cursor, (value - 11) * 8);
        }
        const auto code_size = static_cast<uint64_t>(header[1]);
        Need(code_size && code_size <= code_segment->end - begin &&
             begin <= std::numeric_limits<uint64_t>::max() - code_size,
             "invalid OAT method code size");
        ranges.emplace_back(begin, begin + code_size);
    }
    return ranges;
}

static std::pair<std::vector<Site>, std::vector<Site>> FinishAnalysis(
    SiteMap&& gs, SiteMap&& syscalls) {
    std::vector<Site> a, b;
    a.reserve(gs.size());
    b.reserve(syscalls.size());
    for (auto& [_, site] : gs) a.push_back(std::move(site));
    for (auto& [_, site] : syscalls) b.push_back(std::move(site));
    std::ranges::sort(a, {}, &Site::address);
    std::ranges::sort(b, {}, &Site::address);
    return {std::move(a), std::move(b)};
}

static std::pair<std::vector<Site>, std::vector<Site>> Analyze(std::string_view text, std::span<const char> image,
                                                               const std::vector<Segment> &segments,
                                                               const std::wstring &decoder, const fs::path &snapshot,
                                                               bool recover_nterp) {
    SiteMap gs, syscalls;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t e = text.find('\n', pos);
        const auto line = text.substr(pos, e == text.npos ? text.size() - pos : e - pos);
        pos = e == text.npos ? text.size() : e + 1;
        AnalyzeDecodedLine(line, image, segments, decoder, snapshot, gs, syscalls);
    }

    // Recover GS loads whose prefix bytes are swallowed into a neighboring
    // instruction by linear disassembly of Nterp's generated opcode tables.
    // Only inspect prefix bytes inside a decoder-reported instruction, then
    // confirm the complete absolute load independently with LLVM. App ODEX
    // files do not contain Nterp's generated opcode tables, so avoid rescanning
    // every embedded byte sequence there.
    if (recover_nterp) {
    pos = 0;
    while (pos < text.size()) {
        const size_t e = text.find('\n', pos);
        const auto line = text.substr(pos, e == text.npos ? text.size() - pos : e - pos);
        pos = e == text.npos ? text.size() : e + 1;
        const size_t colon = line.find(':');
        if (colon == line.npos) continue;
        const auto address_text = line.substr(0, colon);
        const size_t first = address_text.find_first_not_of(" \t");
        if (first == address_text.npos ||
            !std::all_of(address_text.begin() + static_cast<std::ptrdiff_t>(first), address_text.end(),
                         [](unsigned char ch) { return std::isxdigit(ch) != 0; }))
            continue;
        const auto decoded_address = ParseHex(address_text.substr(first));
        size_t cursor = colon + 1;
        const Bytes decoded = ReadInstructionBytes(line, cursor);
        for (size_t index = 1; index + 1 < decoded.size(); ++index) {
            const auto prefix = static_cast<uint8_t>(decoded[index]);
            const auto rex = static_cast<uint8_t>(decoded[index + 1]);
            if (prefix != 0x65 || (rex != 0x48 && rex != 0x4c)) continue;
            const auto address = decoded_address + index;
            const Segment* containing = nullptr;
            for (const auto& segment : segments) {
                if (address >= segment.begin && address <= segment.end &&
                    9 <= segment.end - address) {
                    containing = &segment;
                    break;
                }
            }
            if (!containing) continue;
            const auto file_offset = containing->offset + address - containing->begin;
            if (file_offset > image.size() || 9 > image.size() - file_offset) continue;
            const auto encoding = image.subspan(static_cast<size_t>(file_offset), 9);
            if (static_cast<uint8_t>(encoding[2]) != 0x8b ||
                (static_cast<uint8_t>(encoding[3]) & 0xc7) != 0x04 ||
                static_cast<uint8_t>(encoding[4]) != 0x25 || gs.contains(address))
                continue;
            auto corrected = CorrectNterpInstruction(decoder, snapshot, address, encoding);
            Need(corrected.address == address && corrected.size == encoding.size() &&
                 std::equal(corrected.bytes.begin(), corrected.bytes.begin() + corrected.size,
                            reinterpret_cast<const unsigned char*>(encoding.data())),
                 "invalid recovered Nterp GS load");
            corrected.offset = file_offset;
            gs.emplace(address, std::move(corrected));
        }
    }
    }
    return FinishAnalysis(std::move(gs), std::move(syscalls));
}

static void WriteAtomic(const fs::path &destination, std::span<const char> bytes) {
    static std::atomic<uint64_t> sequence{};
    fs::path temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        temporary = destination.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                    std::to_wstring(sequence.fetch_add(1, std::memory_order_relaxed));
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (file != INVALID_HANDLE_VALUE) break;
        const auto error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
            throw std::system_error(static_cast<int>(error), std::system_category(),
                                    "cannot create syscall preparation temporary output");
    }
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot reserve a unique syscall preparation output");
    struct Cleanup {
        fs::path path;
        HANDLE file;
        bool published = false;
        ~Cleanup() {
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            if (!published) { std::error_code ignored; fs::remove(path, ignored); }
        }
    } cleanup{temporary, file};

    size_t written = 0;
    while (written < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min)(bytes.size() - written,
            static_cast<size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD count = 0;
        if (!WriteFile(file, bytes.data() + written, chunk, &count, nullptr) || count == 0)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "cannot write syscall preparation output");
        written += count;
    }
    if (!FlushFileBuffers(file))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot flush syscall preparation output");
    if (!CloseHandle(file))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot close syscall preparation output");
    cleanup.file = INVALID_HANDLE_VALUE;
    if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "cannot publish syscall preparation output");
    }
    cleanup.published = true;
}

static bool ParseCount(const wchar_t* value, std::uint32_t maximum, std::uint32_t& result) {
    if (!value || !*value) return false;
    wchar_t* end = nullptr;
    errno = 0;
    const auto parsed = std::wcstoul(value, &end, 10);
    if (errno || !end || *end || parsed > maximum) return false;
    result = static_cast<std::uint32_t>(parsed);
    return true;
}

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc >= 3 && std::wstring_view(argv[1]) == L"aot-plan") {
            std::wstring decoder=L"llvm-objdump";
            fs::path oatdump;
            for (int i=3;i<argc;++i) {
                if (std::wstring_view(argv[i])==L"--objdump" && i+1<argc) decoder=argv[++i];
                else if (std::wstring_view(argv[i])==L"--oatdump" && i+1<argc) oatdump=argv[++i];
                else throw std::runtime_error("invalid AOT planner option");
            }
            PrepareAot(argv[2],FindExe(decoder),oatdump);
            return 0;
        }
        if (argc >= 3 && std::wstring_view(argv[1]) == L"fips-plan") {
            fs::path layout;
            fs::path symbols_elf;
            std::wstring symbols_zip_url;
            std::string symbols_library_path;
            for (int i=3;i<argc;++i) {
                if (std::wstring_view(argv[i])==L"--layout" && i+1<argc) layout=argv[++i];
                else if (std::wstring_view(argv[i])==L"--symbols-elf" && i+1<argc) symbols_elf=argv[++i];
                else if (std::wstring_view(argv[i])==L"--symbols-zip-url" && i+1<argc)
                    symbols_zip_url=argv[++i];
                else if (std::wstring_view(argv[i])==L"--symbols-library-path" && i+1<argc)
                    symbols_library_path=fs::path(argv[++i]).generic_string();
                else throw std::runtime_error("invalid FIPS planner option");
            }
            Need(layout.empty() || (symbols_elf.empty() && symbols_zip_url.empty()),
                 "select either a binary layout or external symbols");
            Need(symbols_elf.empty() || symbols_zip_url.empty(), "select one external symbol source");
            Need(symbols_zip_url.empty() || !symbols_library_path.empty(),
                 "AOSP symbol ZIP planning requires the library's image-relative path");
            PrepareFips(argv[2],layout,symbols_elf,symbols_zip_url,symbols_library_path);
            return 0;
        }
        if (argc >= 5 && std::wstring_view(argv[1]) == L"capture-bundle") {
            // capture-bundle <system-root> <framework-out> <app-out>
            //   [--bridge <winand_art_bridge.dll>] <lib-count> <libs...>
            // The bridge is resolved from --bridge when supplied, else from
            // WINAND_BRIDGE_DLL, else beside this tool (winandsys bin layout).
            std::uint32_t count_index = 5;
            fs::path bridge;
            if (argc >= 8 && std::wstring_view(argv[5]) == L"--bridge") {
                bridge = argv[6];
                count_index = 7;
            }
            std::uint32_t count = 0;
            Need(static_cast<std::uint32_t>(argc) > count_index &&
                     ParseCount(argv[count_index], 4096, count) &&
                     static_cast<std::uint64_t>(count_index + 1) + count == static_cast<std::uint64_t>(argc),
                 "invalid app library count for capture-bundle");
            std::vector<const wchar_t*> libs;
            libs.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) libs.push_back(argv[count_index + 1 + i]);
            // Load the bridge dynamically: linking it would cycle with the
            // guest-unwinder prepared-plan target that also uses this tool.
            using CaptureFn = int (WINAPI*)(const wchar_t*, const wchar_t*, const wchar_t*,
                std::uint32_t, const wchar_t* const*, wchar_t*, std::uint32_t);
            if (bridge.empty()) {
                wchar_t configured[32768]{};
                const auto length = ::GetEnvironmentVariableW(L"WINAND_BRIDGE_DLL",
                                                              configured,
                                                              static_cast<DWORD>(std::size(configured)));
                if (length && length < std::size(configured)) bridge = fs::path(std::wstring_view(configured, length));
            }
            if (bridge.empty()) {
                wchar_t bridge_path[32768]{};
                Need(::GetModuleFileNameW(nullptr, bridge_path,
                         static_cast<DWORD>(std::size(bridge_path))) > 0,
                     "cannot locate the ART bridge DLL");
                bridge = fs::path(bridge_path).parent_path() / L"winand_art_bridge.dll";
            }
            HMODULE handle = ::LoadLibraryExW(bridge.c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            Need(handle != nullptr, "cannot load winand_art_bridge.dll for bundle capture");
            const auto capture = reinterpret_cast<CaptureFn>(
                ::GetProcAddress(handle, "WinAndCaptureBundleV1"));
            Need(capture != nullptr, "winand_art_bridge.dll lacks WinAndCaptureBundleV1");
            wchar_t error[4096]{};
            const wchar_t* framework_out =
                std::wstring_view(argv[3]) == L"-" ? nullptr : argv[3];
            const int result = capture(argv[2], framework_out, argv[4], count,
                libs.data(), error, static_cast<std::uint32_t>(std::size(error)));
            ::FreeLibrary(handle);
            if (result != ERROR_SUCCESS) {
                std::string message = "bundle capture failed";
                if (error[0]) {
                    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, error, -1,
                        nullptr, 0, nullptr, nullptr);
                    if (needed > 1) {
                        message.resize(static_cast<size_t>(needed - 1));
                        ::WideCharToMultiByte(CP_UTF8, 0, error, -1,
                            message.data(), needed, nullptr, nullptr);
                    }
                }
                throw std::runtime_error(message);
            }
            return 0;
        }
        throw std::runtime_error("usage: winand_native_prep.exe <aot-plan|fips-plan|capture-bundle> ...");
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
