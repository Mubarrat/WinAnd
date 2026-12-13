#include "package_file.h"

#include "encoding.h"

#include <windows.h>

#include <cstdint>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>

namespace winand {
namespace {

constexpr std::string_view magic = "WINANDPK";
constexpr size_t footer_size = 24;

std::uint64_t read_integer(std::span<const char>& bytes, size_t width) {
    if (bytes.size() < width)
        throw std::runtime_error("Truncated WinAnd package overlay");
    std::uint64_t result = 0;
    for (size_t index = 0; index < width; ++index)
        result |= std::uint64_t(static_cast<unsigned char>(bytes[index])) << (index * 8);
    bytes = bytes.subspan(width);
    return result;
}

void write_integer(std::ostream& output, std::uint64_t value, size_t width) {
    for (size_t index = 0; index < width; ++index)
        output.put(static_cast<char>((value >> (index * 8)) & 0xff));
}

std::optional<size_t> certificate_offset(std::span<const char> bytes) {
    auto number = [&](size_t offset, size_t size) {
        auto field = bytes.subspan(offset, size);
        return read_integer(field, size);
    };
    if (bytes.size() < 64 || number(0, 2) != 0x5a4d)
        return {};
    const size_t pe = static_cast<size_t>(number(60, 4));
    if (pe > bytes.size() || bytes.size() - pe < 26 || number(pe, 4) != 0x00004550)
        return {};
    const auto optional_size = number(pe + 20, 2);
    const size_t optional = pe + 24;
    const auto format = number(optional, 2);
    if (format != 0x10b && format != 0x20b)
        return {};
    const size_t directories = format == 0x10b ? 96 : 112;
    const size_t security = directories + 4 * 8;
    if (optional_size < security + 8 || optional_size > bytes.size() - optional ||
        number(optional + directories - 4, 4) <= 4)
        return {};
    const auto offset = number(optional + security, 4);
    const auto size = number(optional + security + 4, 4);
    if (offset < optional + optional_size || offset % 8 || offset > bytes.size() ||
        size < 8 || size > bytes.size() - offset)
        return {};
    return static_cast<size_t>(offset);
}

bool footer_matches(std::span<const char> bytes, size_t end) {
    return end >= footer_size &&
        std::string_view(bytes.data() + end - footer_size, magic.size()) == magic;
}

std::optional<size_t> overlay_end(std::span<const char> bytes) {
    if (footer_matches(bytes, bytes.size()))
        return bytes.size();
    const auto certificate = certificate_offset(bytes);
    if (!certificate)
        return {};
    // The PE certificate table is aligned to eight bytes and follows the signed image.
    for (size_t pad = 0; pad < 8 && pad <= *certificate; ++pad) {
        const size_t end = *certificate - pad;
        if (footer_matches(bytes, end))
            return end;
        if (!end || bytes[end - 1] != 0)
            break;
    }
    return {};
}

} // namespace

PackageFile::PackageFile(const std::filesystem::path& path, bool prefer_memory) {
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot open package: " + encode_text(path.wstring(), Encoding::Utf8));

    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
        static_cast<std::uint64_t>(length.QuadPart) > (std::numeric_limits<size_t>::max)()) {
        CloseHandle(file);
        throw std::runtime_error("Cannot determine package size");
    }
    const auto size = static_cast<size_t>(length.QuadPart);
    if (!size) {
        CloseHandle(file);
        return;
    }
    if (prefer_memory && size <= 64 * 1024 * 1024) {
        try {
            memory_.resize(size);
        } catch (...) {
            CloseHandle(file);
            throw;
        }
        DWORD read{};
        const auto ok = ReadFile(file, memory_.data(), static_cast<DWORD>(size), &read, nullptr);
        CloseHandle(file);
        if (!ok || read != size)
            throw std::runtime_error("Cannot read package");
        view_ = memory_;
        return;
    }
    const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping)
        throw std::runtime_error("Cannot map package");
    const auto view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
    CloseHandle(mapping);
    if (!view)
        throw std::runtime_error("Cannot map package view");
    view_ = {static_cast<const char*>(view), size};
}

PackageFile::~PackageFile() {
    if (memory_.empty() && !view_.empty())
        UnmapViewOfFile(view_.data());
}

std::span<const char> PackageFile::bytes() const {
    return view_;
}

bool has_pe_certificate(std::span<const char> executable) {
    return certificate_offset(executable).has_value();
}

std::vector<ExpandedPackageView> expanded_packages(std::span<const char> executable) {
    const auto position = overlay_end(executable);
    if (!position) return {};
    auto footer = executable.first(*position).last(footer_size).subspan(magic.size());
    if (read_integer(footer, 4) != 1)
        throw std::runtime_error("Unsupported WinAnd package overlay version");
    const auto count = read_integer(footer, 4);
    const auto offset = read_integer(footer, 8);
    if (!count || offset > *position - footer_size)
        throw std::runtime_error("Invalid WinAnd package index");
    constexpr size_t expanded_footer_size = 20;
    if (offset < expanded_footer_size) return {};
    // The WINANDEX footer immediately precedes the optional WINANDAB app
    // bundle section, which ends where the WINANDPK records begin. Scan
    // backwards for the footer, requiring the WINANDAB magic (or legacy
    // adjacency to the records) right after it.
    const auto records_start = static_cast<size_t>(offset);
    std::optional<size_t> footer_at;
    for (size_t pos = records_start - expanded_footer_size;;) {
        auto candidate = executable.subspan(pos, expanded_footer_size);
        if (std::string_view(candidate.data(), 8) == "WINANDEX") {
            auto fields = candidate.subspan(8);
            const auto version = read_integer(fields, 4);
            const auto candidate_start = read_integer(fields, 8);
            const bool followed = pos + expanded_footer_size == records_start ||
                (pos + expanded_footer_size + 8 <= records_start &&
                 std::string_view(executable.data() + pos + expanded_footer_size, 8) == "WINANDAB");
            if (version == 1 && candidate_start <= pos && followed) {
                footer_at = pos;
                break;
            }
        }
        if (pos == 0) break;
        --pos;
    }
    if (!footer_at) return {};
    const auto end = *footer_at;
    auto expanded_footer = executable.subspan(end, expanded_footer_size).subspan(8);
    if (read_integer(expanded_footer, 4) != 1)
        throw std::runtime_error("Unsupported WinAnd expanded package version");
    const auto start = read_integer(expanded_footer, 8);
    if (start > end) throw std::runtime_error("Invalid WinAnd expanded package offset");
    auto entries = executable.subspan(static_cast<size_t>(start), end - static_cast<size_t>(start));
    std::vector<ExpandedPackageView> result;
    while (!entries.empty()) {
        const auto index = read_integer(entries, 4);
        const auto container_size = read_integer(entries, 4);
        const auto name_size = read_integer(entries, 4);
        const auto size = read_integer(entries, 8);
        if (index >= count || container_size > entries.size() || !name_size ||
            name_size > entries.size() - container_size ||
            size > entries.size() - container_size - name_size)
            throw std::runtime_error("Invalid WinAnd expanded package entry");
        const auto container = entries.first(static_cast<size_t>(container_size));
        entries = entries.subspan(container.size());
        const auto name = entries.first(static_cast<size_t>(name_size));
        entries = entries.subspan(name.size());
        result.push_back({static_cast<size_t>(index), {container.data(), container.size()},
                          {name.data(), name.size()}, entries.first(static_cast<size_t>(size))});
        entries = entries.subspan(static_cast<size_t>(size));
    }
    return result;
}

std::vector<PackageView> embedded_packages(std::span<const char> executable) {
    const auto position = overlay_end(executable);
    if (!position)
        return {};
    auto footer = executable.first(*position).last(footer_size).subspan(magic.size());
    const auto version = read_integer(footer, 4);
    if (version != 1)
        throw std::runtime_error("Unsupported WinAnd package overlay version");
    const auto count = read_integer(footer, 4);
    const auto offset = read_integer(footer, 8);
    const auto end = *position - footer_size;
    if (offset > end || !count || count > (end - offset) / 13)
        throw std::runtime_error("Invalid WinAnd package index");
    auto entries = executable.subspan(static_cast<size_t>(offset), end - static_cast<size_t>(offset));
    std::vector<PackageView> files;
    files.reserve(static_cast<size_t>(count));
    for (std::uint64_t index = 0; index < count; ++index) {
        const auto name_size = read_integer(entries, 4);
        const auto size = read_integer(entries, 8);
        if (!name_size || name_size > entries.size() || size > entries.size() - name_size)
            throw std::runtime_error("Invalid WinAnd package entry");
        auto name = utf16(std::string_view(entries.data(), static_cast<size_t>(name_size)));
        if (name.find_first_of(L"/\\:") != name.npos || name.find(L'\0') != name.npos)
            throw std::runtime_error("Invalid WinAnd package name");
        entries = entries.subspan(static_cast<size_t>(name_size));
        files.push_back({std::move(name), entries.first(static_cast<size_t>(size))});
        entries = entries.subspan(static_cast<size_t>(size));
    }
    if (!entries.empty())
        throw std::runtime_error("Invalid WinAnd package overlay length");
    return files;
}

namespace {

class OverlayWriter {
public:
    explicit OverlayWriter(const std::filesystem::path& executable)
        : offset_(std::filesystem::file_size(executable)),
          output_(executable, std::ios::binary | std::ios::app) {
        output_.exceptions(std::ios::failbit | std::ios::badbit);
    }

    void Add(std::wstring_view filename, std::span<const char> bytes) {
        const auto name = encode_text(filename, Encoding::Utf8);
        write_integer(output_, name.size(), 4);
        write_integer(output_, bytes.size(), 8);
        output_.write(name.data(), static_cast<std::streamsize>(name.size()));
        if (!bytes.empty())
            output_.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    void Finish(size_t count) {
        output_.write(magic.data(), static_cast<std::streamsize>(magic.size()));
        write_integer(output_, 1, 4);
        write_integer(output_, count, 4);
        write_integer(output_, offset_, 8);
        output_.close();
    }

private:
    std::uintmax_t offset_;
    std::ofstream output_;
};

void ValidateCount(size_t count) {
    if (!count || count > UINT32_MAX)
        throw std::runtime_error("Invalid number of packages");
}

} // namespace

void append_package_views(const std::filesystem::path& executable, std::span<const PackageView> files) {
    ValidateCount(files.size());
    OverlayWriter writer(executable);
    for (const auto& file : files)
        writer.Add(file.name, file.bytes);
    writer.Finish(files.size());
}

void append_packages(const std::filesystem::path& executable, std::span<const std::filesystem::path> files) {
    ValidateCount(files.size());
    OverlayWriter writer(executable);
    for (const auto& file : files) {
        const PackageFile package(file);
        writer.Add(file.filename().wstring(), package.bytes());
    }
    writer.Finish(files.size());
}

} // namespace winand
