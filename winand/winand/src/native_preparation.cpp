#include "native_preparation.h"

#include "encoding.h"
#include "json.h"
#include "package_file.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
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

std::wstring Hex(Bytes bytes) {
    constexpr std::wstring_view digits = L"0123456789abcdef";
    std::wstring result;
    result.reserve(bytes.size() * 2);
    for (const unsigned char byte : bytes) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

std::wstring Digest(Bytes bytes) {
    std::array<unsigned char, 32> hash{};
    if (bytes.size() > ULONG_MAX ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                   static_cast<ULONG>(bytes.size()), hash.data(), static_cast<ULONG>(hash.size())) < 0)
        throw std::runtime_error("Cannot calculate SHA-256");
    return Hex({reinterpret_cast<const char*>(hash.data()), hash.size()});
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
        if (!GetExitCodeProcess(process.get(), &status) || status != 0) {
            const PackageFile diagnostics(error.path());
            const auto bytes = diagnostics.bytes();
            throw std::runtime_error("LLVM objdump failed: " + std::string(bytes.begin(), bytes.end()));
        }
    }
    const PackageFile result(output.path());
    const auto bytes = result.bytes();
    return {bytes.begin(), bytes.end()};
}

fs::path FindDecoder(const std::string& name) {
    const auto path = utf16(name);
    if (fs::path(path).has_parent_path()) return fs::absolute(path);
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
};

std::vector<Site> SyscallSites(Bytes image, std::span<const Segment> segments, const fs::path& decoder,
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
    static const std::regex instruction(R"(^[ \t]*([0-9a-f]+):[ \t]+((?:[0-9a-f]{2}[ \t]+)+)syscall[ \t\r]*$)");
    std::map<uint64_t, Site> sites;
    for (std::string line; std::getline(output, line);) {
        const auto end = line.find_last_not_of(" \t\r");
        if (end < 7 || end == std::string::npos) continue;
        const auto text = std::string_view(line).substr(0, end + 1);
        if (!text.ends_with("syscall") || (text[end - 7] != '\t' && text[end - 7] != ' ')) continue;
        std::smatch match;
        if (!std::regex_match(line, match, instruction))
            throw std::runtime_error("Cannot parse decoded syscall instruction");
        const auto encoding = match[2].str();
        std::string packed;
        std::ranges::copy_if(encoding, std::back_inserter(packed), [](char c) { return c != ' ' && c != '\t'; });
        if (packed != "0f05") throw std::runtime_error("Unsupported decoded syscall encoding");
        const auto address = std::stoull(match[1].str(), nullptr, 16);
        const auto offset = SiteOffset(image, segments, address, opcode);
        sites.try_emplace(address, Site{address, offset});
    }
    std::vector<Site> result;
    for (auto& [address, site] : sites) result.push_back(std::move(site));
    return result;
}

} // namespace

PreparedSyscalls PrepareApkSyscalls(Bytes image, Bytes package) {
    if (image.size() < 64 || std::memcmp(image.data(), "\x7f" "ELF\x02\x01\x01", 7) ||
        Number(image, 16, 2) != 3 || Number(image, 18, 2) != 62)
        throw std::runtime_error("APK x86-64 native member is not an ELF shared object");
    const auto segments = ExecutableSegments(image);
    constexpr std::string_view opcode("\x0f\x05", 2);
    if (std::ranges::none_of(segments, [&](const Segment& segment) {
        return std::string_view(image.data() + segment.offset, static_cast<size_t>(segment.size)).find(opcode) !=
            std::string_view::npos;
    })) return {};

    std::wstring override_path(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"WINAND_LLVM_OBJDUMP", override_path.data(),
                                                 static_cast<DWORD>(override_path.size()));
    if (length >= override_path.size()) throw std::runtime_error("WINAND_LLVM_OBJDUMP path is too long");
    override_path.resize(length);
    const auto decoder = FindDecoder(override_path.empty() ? "llvm-objdump" : encode_text(override_path, Encoding::Utf8));
    bool normalized = false;
    const auto sites = SyscallSites(image, segments, decoder, normalized);
    if (sites.empty()) return {};
    const std::array version_args{std::wstring(L"--version")};
    auto version = Decode(decoder, version_args);
    const auto end = version.find_last_not_of(" \r\n\t");
    if (end == std::string::npos) throw std::runtime_error("LLVM objdump returned no version");
    version.resize(end + 1);
    if (normalized) version += " (normalized ELF symbol indices)";

    PreparedSyscalls result;
    result.executable.assign(image.begin(), image.end());
    Value::Array records;
    std::set<size_t> offsets;
    uint64_t previous_end = 0;
    for (const auto& site : sites) {
        if (site.address < previous_end || !offsets.insert(site.offset).second ||
            !offsets.insert(site.offset + 1).second || site.address > (uint64_t{1} << 53) - 2)
            throw std::runtime_error("Overlapping or unrepresentable syscall site");
        result.executable[site.offset + 1] = '\x0b';
        records.push_back(Value{Value::Object{
            {L"address", Value{static_cast<double>(site.address)}},
            {L"offset", Value{static_cast<double>(site.offset)}},
            {L"bytes", Value{std::wstring(L"0f05")}},
            {L"instruction", Value{std::wstring(L"syscall")}}
        }});
        previous_end = site.address + 2;
    }
    const Value manifest{Value::Object{
        {L"kind", Value{std::wstring(L"guest-syscall-image")}},
        {L"version", Value{1.0}},
        {L"sha256", Value{Digest(image)}},
        {L"package_sha256", Value{Digest(package)}},
        {L"translated_sha256", Value{Digest(result.executable)}},
        {L"decoder", Value{decode_text(version)}},
        {L"syscalls", Value{std::move(records)}}
    }};
    result.manifest = encode_text(manifest.serialize() + L"\n", Encoding::Utf8);
    return result;
}
} // namespace winand::cli
