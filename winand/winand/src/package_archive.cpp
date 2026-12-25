#include "package_archive.h"
#include "native_preparation.h"

#include "package_file.h"
#include "encoding.h"
#include "zip_inflate.h"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace winand::cli {

struct ExpansionBudget {
    ExpansionScan scan = ExpansionScan::Enabled;
    std::uintmax_t disk_bytes = std::numeric_limits<std::uintmax_t>::max();
    std::uint64_t scan_bytes = 8ull * 1024 * 1024 * 1024;
    size_t scan_entries = 200000;

    void RequireDisk(std::uintmax_t bytes) {
        if (bytes > disk_bytes)
            throw std::runtime_error("Not enough free space on the output drive for the staged executable");
        disk_bytes -= bytes;
    }
};

namespace {

std::uint32_t Number(std::span<const char> bytes, size_t offset, size_t width) {
    std::uint32_t value = 0;
    for (size_t byte = 0; byte < width; ++byte)
        value |= std::uint32_t(static_cast<unsigned char>(bytes[offset + byte])) << (byte * 8);
    return value;
}

} // namespace

PackageArchive::PackageArchive(std::span<const char> bytes) : bytes_(bytes) {
    constexpr size_t tail_size = 22;
    if (bytes.size() < tail_size)
        return;
    const auto earliest = bytes.size() > tail_size + 65535 ? bytes.size() - tail_size - 65535 : 0;
    size_t tail = bytes.size() - tail_size;
    for (;;) {
        if (Number(bytes, tail, 4) == 0x06054b50 &&
            Number(bytes, tail + 20, 2) == bytes.size() - tail - tail_size)
            break;
        if (tail == earliest)
            return;
        --tail;
    }
    if (Number(bytes, tail + 4, 4) || Number(bytes, tail + 8, 2) != Number(bytes, tail + 10, 2))
        return;
    const auto count = Number(bytes, tail + 10, 2);
    const auto directory_size = Number(bytes, tail + 12, 4);
    size_t cursor = Number(bytes, tail + 16, 4);
    if (cursor > tail || directory_size > tail - cursor)
        return;
    const auto end = cursor + directory_size;
    const auto directory_start = cursor;
    for (unsigned index = 0; index < count; ++index) {
        if (end - cursor < 46 || Number(bytes, cursor, 4) != 0x02014b50)
            return;
        const auto name_size = Number(bytes, cursor + 28, 2);
        const auto extra_size = Number(bytes, cursor + 30, 2);
        const auto comment_size = Number(bytes, cursor + 32, 2);
        if (name_size + extra_size + comment_size > end - cursor - 46)
            return;
        const std::string_view name(bytes.data() + cursor + 46, name_size);
        const auto flags = Number(bytes, cursor + 8, 2);
        const auto method = Number(bytes, cursor + 10, 2);
        const auto compressed = Number(bytes, cursor + 20, 4);
        const auto size = Number(bytes, cursor + 24, 4);
        size_t offset = Number(bytes, cursor + 42, 4);
        cursor += 46 + name_size + extra_size + comment_size;
        if ((flags & 1) || (method != 0 && method != 8) ||
            offset > directory_start || directory_start - offset < 30 ||
            Number(bytes, offset, 4) != 0x04034b50)
            continue;
        offset += 30 + Number(bytes, offset + 26, 2) + Number(bytes, offset + 28, 2);
        if (offset > directory_start || compressed > directory_start - offset ||
            (method == 0 && size != compressed))
            continue;
        entries_.try_emplace(name, Entry{offset, compressed, size, method});
    }
    complete_ = cursor == end && entries_.size() == count;
}

std::vector<char> PackageArchive::Read(std::string_view name, size_t max_size) const {
    const auto found = entries_.find(name);
    if (found == entries_.end() || found->second.size > max_size)
        return {};
    const auto& entry = found->second;
    const auto data = bytes_.subspan(entry.offset, entry.compressed);
    if (entry.method == 8)
        return InflateZipMember(data, entry.size);
    return {data.begin(), data.end()};
}

std::vector<std::string_view> PackageArchive::Names() const {
    std::vector<std::string_view> names;
    names.reserve(entries_.size());
    for (const auto& [name, entry] : entries_)
        names.push_back(name);
    return names;
}

void PackageArchive::CheckExpansionBudget(ExpansionBudget& budget, std::string_view container) const {
    constexpr size_t mib = 1024 * 1024;
    constexpr size_t max_entry_size = 512 * mib;
    constexpr size_t max_ratio = 200;
    if (!complete_)
        throw std::runtime_error("Cannot validate ZIP package: malformed or unsupported archive");
    const bool scan = budget.scan == ExpansionScan::Enabled;
    if (scan) {
        if (entries_.size() > budget.scan_entries)
            throw std::runtime_error("ZIP expansion exceeds the entry limit; use --no-scan for a trusted package");
        budget.scan_entries -= entries_.size();
    }

    std::vector<std::pair<size_t, size_t>> ranges;
    if (scan)
        ranges.reserve(entries_.size());
    for (const auto& [name, entry] : entries_) {
        if (scan) {
            if (entry.size > max_entry_size || entry.size > budget.scan_bytes ||
                (entry.size > 16 * mib && entry.compressed < (entry.size + max_ratio - 1) / max_ratio))
                throw std::runtime_error(
                    "ZIP expansion exceeds the size or compression ratio limit; use --no-scan for a trusted package");
            budget.scan_bytes -= entry.size;
        }
        if (!container.empty() || !name.ends_with(".apk")) {
            budget.RequireDisk(20 + container.size() + name.size());
            budget.RequireDisk(entry.size);
        }
        if (scan && entry.compressed)
            ranges.emplace_back(entry.offset, entry.offset + entry.compressed);
    }
    std::ranges::sort(ranges);
    for (size_t index = 1; index < ranges.size(); ++index) {
        if (ranges[index].first < ranges[index - 1].second)
            throw std::runtime_error(
                "ZIP package contains overlapping member data; use --no-scan for a trusted package");
    }

    for (const auto& [name, entry] : entries_) {
        if (!name.ends_with(".apk"))
            continue;
        if (!container.empty()) {
            if (scan)
                throw std::runtime_error(
                    "ZIP package exceeds the supported APK scan depth; use --no-scan for a trusted package");
            continue;
        }
        const auto data = bytes_.subspan(entry.offset, entry.compressed);
        if (entry.method == 0) {
            PackageArchive(data).CheckExpansionBudget(budget, name);
        } else {
            const auto apk = InflateZipMember(data, entry.size);
            PackageArchive(apk).CheckExpansionBudget(budget, name);
        }
    }
}

void CheckPackageExpansion(std::span<const std::filesystem::path> packages) {
    ExpansionBudget budget;
    for (const auto& path : packages) {
        const PackageFile package(path);
        const PackageArchive archive(package.bytes());
        if (archive.IsZip())
            archive.CheckExpansionBudget(budget);
    }
}

bool PackageArchive::IsZip() const {
    const auto signature = bytes_.size() >= 4 ? Number(bytes_, 0, 4) : 0;
    return complete_ || !entries_.empty() || signature == 0x04034b50 || signature == 0x06054b50;
}

void PackageArchive::VisitExpanded(const ExpandedEntry& visit, std::string_view container) const {
    for (const auto& [name, entry] : entries_) {
        const auto stored = bytes_.subspan(entry.offset, entry.compressed);
        const auto expanded = entry.method == 8 ? InflateZipMember(stored, entry.size) : std::vector<char>{};
        const std::span<const char> data = entry.method == 8 ? std::span<const char>(expanded) : stored;
        if (container.empty() && name.ends_with(".apk"))
            PackageArchive(data).VisitExpanded(visit, name);
        else
            visit(container, name, data);
    }
}

std::uint64_t AppendExpandedPackages(const std::filesystem::path& executable,
                                     std::span<const PackageView> packages, ExpansionScan scan) {
    ExpansionBudget budget{scan, std::filesystem::space(executable.parent_path()).available};
    // The staged PE already occupies disk space. Account for both overlay
    // footers and the complete original package records still to be written.
    budget.RequireDisk(20 + 16 + 24);
    for (const auto& package : packages) {
        budget.RequireDisk(12 + encode_text(package.name, Encoding::Utf8).size());
        budget.RequireDisk(package.bytes.size());
    }
    std::vector<PackageArchive> archives;
    archives.reserve(packages.size());
    for (const auto& package : packages) {
        auto& archive = archives.emplace_back(package.bytes);
        if (archive.IsZip())
            archive.CheckExpansionBudget(budget);
    }

    const auto start = std::filesystem::file_size(executable);
    std::ofstream output(executable, std::ios::binary | std::ios::app);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    const auto write_integer = [&](std::uint64_t value, unsigned width) {
        for (unsigned byte = 0; byte < width; ++byte)
            output.put(static_cast<char>((value >> (8 * byte)) & 0xff));
    };
    // V1 records contain a zero-based package index, two name lengths and a
    // payload length, followed by the container name, member name and raw data.
    constexpr std::string_view prepared_prefix = ".winand/prepared/";
    const auto write_entry = [&](size_t index, std::string_view container, std::string_view name,
                                 std::span<const char> data) {
        write_integer(index, 4);
        write_integer(container.size(), 4);
        write_integer(name.size(), 4);
        write_integer(data.size(), 8);
        if (!container.empty()) output.write(container.data(), container.size());
        output.write(name.data(), name.size());
        if (!data.empty()) output.write(data.data(), data.size());
    };
    std::vector<AppBundleLibrary> bundle_libraries;
    for (size_t index = 0; index < archives.size(); ++index) {
        archives[index].VisitExpanded([&](std::string_view container, std::string_view name,
                                          std::span<const char> data) {
            if (name.starts_with(prepared_prefix))
                throw std::runtime_error("APK uses a reserved WinAnd preparation path");
            write_entry(index, container, name, data);
            constexpr std::string_view abi = "lib/x86_64/";
            if (!name.starts_with(abi) || !name.ends_with(".so")) return;
            const auto library = name.substr(abi.size());
            if (library.size() <= 3 || library.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-") != library.npos ||
                data.size() > 256ull * 1024 * 1024)
                throw std::runtime_error("Invalid APK x86-64 native library entry");
            const auto artifacts = PrepareApkSyscalls(data, packages[index].bytes);
            const std::string key = std::string(prepared_prefix) + std::string(name);
            const auto add = [&](std::string_view suffix, std::span<const char> bytes) {
                const auto derived = key + std::string(suffix);
                budget.RequireDisk(20 + container.size() + derived.size());
                budget.RequireDisk(bytes.size());
                write_entry(index, container, derived, bytes);
            };
            auto tls_plan = PrepareApkTls(data);
            add(".winand-tls.bin", tls_plan);
            if (!artifacts.plan.empty()) {
                if (!std::ranges::equal(artifacts.executable, data))
                    add(".winand-syscalls.elf", artifacts.executable);
                add(".winand-syscalls.bin", artifacts.plan);
            }
            bundle_libraries.push_back({std::string(library),
                std::vector<char>(data.begin(), data.end()), std::move(tls_plan),
                artifacts.plan, artifacts.executable});
        });
    }
    // The app-bundle payload must begin at a Windows allocation-granularity
    // boundary so its immutable image payloads can be mapped directly from
    // the package file with MapViewOfFile3. Keep WINANDEX immediately before
    // WINANDAB (the indexed footer contract), and put alignment padding
    // before WINANDEX rather than between the two records.
    std::vector<char> app_bundle;
    if (!bundle_libraries.empty()) {
        try {
            app_bundle = CaptureAppBundle(bundle_libraries);
        } catch (const std::exception& failure) {
            std::fprintf(stderr, "winand: app bundle capture failed (%s); "
                "the package will use pristine native loading\n", failure.what());
            std::fflush(stderr);
        }
    }
    std::uint64_t app_bundle_offset = 0;
    if (!app_bundle.empty()) {
        constexpr std::uint64_t allocation_granularity = 64 * 1024;
        const auto align_up = [=](std::uint64_t value) {
            return (value + allocation_granularity - 1) / allocation_granularity * allocation_granularity;
        };
        const auto position = static_cast<std::uint64_t>(
            static_cast<std::streamoff>(output.tellp()));
        const auto footer_start = align_up(position + 20 + 16) - 20 - 16;
        budget.RequireDisk((footer_start - position) + 20 + 16 + app_bundle.size());
        while (static_cast<std::uint64_t>(static_cast<std::streamoff>(output.tellp())) < footer_start)
            output.put('\0');
    }
    // V1 readers begin at the original package offset and ignore the preceding
    // expansion records. The expanded section ends with its own version and offset.
    output.write("WINANDEX", 8);
    write_integer(1, 4);
    write_integer(start, 8);
    if (!app_bundle.empty()) {
        app_bundle_offset = static_cast<std::uint64_t>(
            static_cast<std::streamoff>(output.tellp()));
        output.write("WINANDAB", 8);
        write_integer(app_bundle.size(), 8);
        output.write(app_bundle.data(), static_cast<std::streamsize>(app_bundle.size()));
    }
    output.close();
    return app_bundle_offset;
}

} // namespace winand::cli
