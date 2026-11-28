#include "package_file.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using Bytes = std::span<const char>;
constexpr std::uint64_t sector = 512;

// Android liblp metadata stores little-endian fields, independent of compiler packing.
std::uint64_t Number(Bytes bytes, size_t offset, size_t width) {
    if (offset > bytes.size() || width > bytes.size() - offset)
        throw std::runtime_error("Truncated Android partition metadata");
    std::uint64_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value |= std::uint64_t(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    return value;
}

Bytes Slice(Bytes bytes, std::uint64_t offset, std::uint64_t length) {
    if (offset > bytes.size() || length > bytes.size() - offset)
        throw std::runtime_error("Partition extent is outside its image");
    return bytes.subspan(static_cast<size_t>(offset), static_cast<size_t>(length));
}

std::uint64_t SectorOffset(std::uint64_t lba) {
    if (lba > UINT64_MAX / sector)
        throw std::runtime_error("Invalid partition sector");
    return lba * sector;
}

Bytes GptPartition(Bytes disk, std::wstring_view name) {
    const auto header = Slice(disk, sector, 92);
    if (std::string_view(header.data(), 8) != "EFI PART")
        throw std::runtime_error("Expected a GPT disk image");

    const auto count = Number(header, 80, 4);
    const auto width = Number(header, 84, 4);
    if (!count || count > 4096 || width < 128 || width > 4096)
        throw std::runtime_error("Invalid GPT entry table");
    const auto entries = Slice(disk, SectorOffset(Number(header, 72, 8)), count * width);
    for (size_t index = 0; index < count; ++index) {
        const auto row = entries.subspan(index * static_cast<size_t>(width), static_cast<size_t>(width));
        std::wstring label;
        for (size_t offset = 56; offset < 128; offset += 2) {
            const auto character = Number(row, offset, 2);
            if (!character)
                break;
            label += static_cast<wchar_t>(character);
        }
        if (label != name)
            continue;
        const auto start = Number(row, 32, 8);
        const auto end = Number(row, 40, 8);
        if (end < start || end == UINT64_MAX)
            throw std::runtime_error("Invalid GPT partition range");
        return Slice(disk, SectorOffset(start), SectorOffset(end - start + 1));
    }
    throw std::runtime_error("GPT partition was not found");
}

struct Table {
    Bytes bytes;
    size_t entry_size;

    size_t Count() const {
        return bytes.size() / entry_size;
    }

    Bytes Entry(size_t index) const {
        return bytes.subspan(index * entry_size, entry_size);
    }
};

Table ReadTable(Bytes header, Bytes data, size_t descriptor, size_t minimum) {
    const auto offset = Number(header, descriptor, 4);
    const auto count = Number(header, descriptor + 4, 4);
    const auto width = Number(header, descriptor + 8, 4);
    if (width < minimum)
        throw std::runtime_error("Invalid Android logical partition table");
    return {Slice(data, offset, count * width), static_cast<size_t>(width)};
}

void Write(std::ofstream& destination, Bytes bytes) {
    while (!bytes.empty()) {
        const auto count = (std::min)(bytes.size(), size_t{1024 * 1024});
        destination.write(bytes.data(), static_cast<std::streamsize>(count));
        bytes = bytes.subspan(count);
    }
}

struct Extent {
    Bytes source;
    std::uint64_t zero_bytes = 0;
};

std::vector<Extent> SystemExtents(Bytes super) {
    constexpr size_t reserved = 4096;
    constexpr size_t geometry_size = 4096;
    const auto geometry = Slice(super, reserved, geometry_size);
    if (Number(geometry, 0, 4) != 0x616c4467)
        throw std::runtime_error("Invalid Android super partition geometry");
    const auto metadata_size = Number(geometry, 40, 4);
    if (metadata_size < 128 || metadata_size > 64 * 1024 * 1024)
        throw std::runtime_error("Invalid Android super metadata size");

    const auto metadata = Slice(super, reserved + 2 * geometry_size, metadata_size);
    if (Number(metadata, 0, 4) != 0x414c5030 || Number(metadata, 4, 2) != 10)
        throw std::runtime_error("Unsupported Android super partition metadata");
    const auto header_size = Number(metadata, 8, 4);
    if (header_size < 128)
        throw std::runtime_error("Invalid Android super metadata header");
    const auto header = Slice(metadata, 0, header_size);
    const auto tables = Slice(metadata, header_size, Number(header, 44, 4));
    const auto partitions = ReadTable(header, tables, 80, 52);
    const auto extents = ReadTable(header, tables, 92, 24);

    for (size_t index = 0; index < partitions.Count(); ++index) {
        const auto partition = partitions.Entry(index);
        const auto name = std::string_view(partition.data(), 36);
        const auto label = name.substr(0, name.find('\0'));
        const auto first = Number(partition, 40, 4);
        const auto count = Number(partition, 44, 4);
        if ((label != "system" && label != "system_a") || !count)
            continue;
        if (first > extents.Count() || count > extents.Count() - first)
            throw std::runtime_error("Invalid system extent table");

        std::vector<Extent> result;
        std::uint64_t total = 0;
        for (size_t extent_index = static_cast<size_t>(first); extent_index < first + count; ++extent_index) {
            const auto extent = extents.Entry(extent_index);
            const auto length = SectorOffset(Number(extent, 0, 8));
            if (length > super.size() - total)
                throw std::runtime_error("Logical system partition is larger than its disk");
            total += length;
            const auto type = Number(extent, 8, 4);
            if (type == 1) {
                result.push_back({{}, length});
            } else if (type == 0 && Number(extent, 20, 4) == 0) {
                result.push_back({Slice(super, SectorOffset(Number(extent, 12, 8)), length), 0});
            } else {
                throw std::runtime_error("Unsupported multi-device or non-linear system extent");
            }
        }
        return result;
    }
    throw std::runtime_error("Android super image has no populated system partition");
}

void WriteSparseSystem(Bytes image, std::ofstream& output) {
    const auto header_size = Number(image, 8, 2);
    const auto chunk_header_size = Number(image, 10, 2);
    const auto block_size = Number(image, 12, 4);
    const auto blocks = Number(image, 16, 4);
    const auto chunks = Number(image, 20, 4);
    if (Number(image, 4, 2) != 1 || header_size < 28 || chunk_header_size < 12 ||
        !block_size || block_size % 4 || header_size > image.size() ||
        chunks > (image.size() - header_size) / chunk_header_size ||
        blocks * block_size > 64ULL * 1024 * 1024 * 1024)
        throw std::runtime_error("Invalid Android sparse image header");

    auto offset = header_size;
    auto remaining = blocks;
    std::array<char, 65536> buffer{};
    for (std::uint64_t index = 0; index < chunks; ++index) {
        const auto header = Slice(image, offset, chunk_header_size);
        const auto type = Number(header, 0, 2);
        const auto chunk_blocks = Number(header, 4, 4);
        const auto total = Number(header, 8, 4);
        if (total < chunk_header_size || chunk_blocks > remaining)
            throw std::runtime_error("Invalid Android sparse chunk header");
        const auto payload = Slice(image, offset + chunk_header_size, total - chunk_header_size);
        offset += total;
        remaining -= chunk_blocks;
        auto length = chunk_blocks * block_size;
        if (type == 0xcac1 && payload.size() == length) {
            Write(output, payload);
        } else if ((type == 0xcac2 && payload.size() == 4) ||
                   (type == 0xcac3 && payload.empty())) {
            for (size_t position = 0; position < buffer.size(); ++position)
                buffer[position] = payload.empty() ? 0 : payload[position % 4];
            while (length) {
                const auto count = (std::min)(length, std::uint64_t{buffer.size()});
                Write(output, Bytes(buffer).first(static_cast<size_t>(count)));
                length -= count;
            }
        } else if (type != 0xcac4 || length || payload.size() != 4) {
            throw std::runtime_error("Invalid Android sparse chunk");
        }
    }
    if (remaining || offset != image.size())
        throw std::runtime_error("Android sparse image length does not match its header");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 3)
            throw std::runtime_error("Usage: winand_unpack_system <sparse-or-disk-image> <system-partition>");
        const winand::PackageFile disk(argv[1]);
        const auto image = disk.bytes();
        std::ofstream output(std::filesystem::path(argv[2]), std::ios::binary | std::ios::trunc);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        if (Number(image, 0, 4) == 0xed26ff3a) {
            WriteSparseSystem(image, output);
            output.close();
            return 0;
        }
        const auto super = image.size() >= 4100 && Number(image, 4096, 4) == 0x616c4467
            ? image : GptPartition(image, L"super");
        const auto extents = SystemExtents(super);
        const std::array<char, 65536> zeros{};
        for (const auto& extent : extents) {
            Write(output, extent.source);
            for (auto left = extent.zero_bytes; left;) {
                const auto count = (std::min)(left, std::uint64_t{zeros.size()});
                output.write(zeros.data(), static_cast<std::streamsize>(count));
                left -= count;
            }
        }
        output.close();
    } catch (const std::exception& error) {
        std::cerr << "Android system image: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
