#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace winand::elf::detail {

struct ElfExecutableRange {
	std::uint64_t begin = 0;
	std::uint64_t end = 0;
};

namespace unwind_detail {

inline std::optional<std::uint64_t> ReadUnsigned(
		std::span<const char> bytes, std::size_t& offset, std::size_t width) noexcept {
	if (width > 8 || offset > bytes.size() || width > bytes.size() - offset)
		return std::nullopt;
	std::uint64_t value = 0;
	for (std::size_t index = 0; index < width; ++index)
		value |= static_cast<std::uint64_t>(
			static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
	offset += width;
	return value;
}

inline std::optional<std::uint64_t> ReadUleb(
		std::span<const char> bytes, std::size_t& offset) noexcept {
	std::uint64_t value = 0;
	for (unsigned shift = 0; shift < 64; shift += 7) {
		if (offset >= bytes.size()) return std::nullopt;
		const auto byte = static_cast<unsigned char>(bytes[offset++]);
		if (shift == 63 && (byte & 0xfe)) return std::nullopt;
		value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
		if (!(byte & 0x80)) return value;
	}
	return std::nullopt;
}

inline std::optional<std::int64_t> ReadSleb(
		std::span<const char> bytes, std::size_t& offset) noexcept {
	std::uint64_t value = 0;
	unsigned shift = 0;
	unsigned char byte = 0;
	for (; shift < 64; shift += 7) {
		if (offset >= bytes.size()) return std::nullopt;
		byte = static_cast<unsigned char>(bytes[offset++]);
		if (shift == 63 && byte != 0 && byte != 0x7f) return std::nullopt;
		value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
		if (!(byte & 0x80)) {
			shift += 7;
			if (shift < 64 && (byte & 0x40))
				value |= (~std::uint64_t{0}) << shift;
			return static_cast<std::int64_t>(value);
		}
	}
	return std::nullopt;
}

inline std::optional<std::uint64_t> ReadEncoded(
		std::span<const char> bytes, std::size_t& offset,
		std::uint8_t encoding, std::uint64_t section_address,
		bool is_range = false) noexcept {
	constexpr std::uint8_t kFormatMask = 0x0f;
	constexpr std::uint8_t kApplicationMask = 0x70;
	constexpr std::uint8_t kIndirect = 0x80;
	constexpr std::uint8_t kAbsptr = 0x00;
	constexpr std::uint8_t kUleb128 = 0x01;
	constexpr std::uint8_t kUdata2 = 0x02;
	constexpr std::uint8_t kUdata4 = 0x03;
	constexpr std::uint8_t kUdata8 = 0x04;
	constexpr std::uint8_t kSleb128 = 0x09;
	constexpr std::uint8_t kSdata2 = 0x0a;
	constexpr std::uint8_t kSdata4 = 0x0b;
	constexpr std::uint8_t kSdata8 = 0x0c;
	constexpr std::uint8_t kPcrel = 0x10;
	constexpr std::uint8_t kAligned = 0x50;
	if (encoding == 0xff || (encoding & kIndirect)) return std::nullopt;

	if (!is_range && (encoding & kApplicationMask) == kAligned) {
		const auto absolute = section_address + offset;
		if (absolute < section_address) return std::nullopt;
		const auto aligned = (absolute + 7) & ~std::uint64_t{7};
		if (aligned < absolute || aligned - section_address > bytes.size())
			return std::nullopt;
		offset = static_cast<std::size_t>(aligned - section_address);
	} else if ((encoding & kApplicationMask) == kAligned) {
		return std::nullopt;
	}

	const auto field_address = section_address + offset;
	if (field_address < section_address) return std::nullopt;
	const auto format = encoding & kFormatMask;
	std::optional<std::uint64_t> unsigned_value;
	std::optional<std::int64_t> signed_value;
	switch (format) {
	case kAbsptr:
		unsigned_value = ReadUnsigned(bytes, offset, 8);
		break;
	case kUleb128:
		unsigned_value = ReadUleb(bytes, offset);
		break;
	case kUdata2:
		unsigned_value = ReadUnsigned(bytes, offset, 2);
		break;
	case kUdata4:
		unsigned_value = ReadUnsigned(bytes, offset, 4);
		break;
	case kUdata8:
		unsigned_value = ReadUnsigned(bytes, offset, 8);
		break;
	case kSleb128:
		signed_value = ReadSleb(bytes, offset);
		break;
	case kSdata2: {
		const auto value = ReadUnsigned(bytes, offset, 2);
		if (value) signed_value = static_cast<std::int16_t>(*value);
		break;
	}
	case kSdata4: {
		const auto value = ReadUnsigned(bytes, offset, 4);
		if (value) signed_value = static_cast<std::int32_t>(*value);
		break;
	}
	case kSdata8: {
		const auto value = ReadUnsigned(bytes, offset, 8);
		if (value) signed_value = static_cast<std::int64_t>(*value);
		break;
	}
	default:
		return std::nullopt;
	}
	if (!unsigned_value && !signed_value) return std::nullopt;

	if (is_range) {
		if (signed_value) {
			if (*signed_value <= 0) return std::nullopt;
			return static_cast<std::uint64_t>(*signed_value);
		}
		if (*unsigned_value == 0) return std::nullopt;
		return unsigned_value;
	}

	std::uint64_t value = unsigned_value.value_or(0);
	if (signed_value) {
		const auto displacement = *signed_value;
		if ((encoding & kApplicationMask) == kPcrel) {
			if (displacement >= 0) {
				const auto delta = static_cast<std::uint64_t>(displacement);
				if (field_address > UINT64_MAX - delta) return std::nullopt;
				value = field_address + delta;
			} else {
				const auto delta = static_cast<std::uint64_t>(-(displacement + 1)) + 1;
				if (field_address < delta) return std::nullopt;
				value = field_address - delta;
			}
		} else {
			value = static_cast<std::uint64_t>(displacement);
		}
	} else if ((encoding & kApplicationMask) == kPcrel) {
		if (field_address > UINT64_MAX - value) return std::nullopt;
		value += field_address;
	} else if ((encoding & kApplicationMask) != 0) {
		return std::nullopt;
	}
	return value;
}

struct Cie {
	std::uint8_t fde_encoding = 0;
	bool has_augmentation_length = false;
};

inline std::optional<Cie> ReadCie(
		std::span<const char> bytes, std::size_t content,
		std::size_t end, std::uint64_t section_address) noexcept {
	std::size_t offset = content;
	if (offset >= end) return std::nullopt;
	const auto version = static_cast<unsigned char>(bytes[offset++]);
	if (version != 1 && version != 3 && version != 4) return std::nullopt;
	const auto augmentation_begin = offset;
	while (offset < end && bytes[offset] != '\0') ++offset;
	if (offset == end) return std::nullopt;
	const auto augmentation = std::string_view(bytes.data() + augmentation_begin,
		offset - augmentation_begin);
	++offset;
	if (version == 4) {
		if (offset > end || end - offset < 2 ||
			static_cast<unsigned char>(bytes[offset]) != 8 ||
			static_cast<unsigned char>(bytes[offset + 1]) != 0)
			return std::nullopt;
		offset += 2;
	}
	if (augmentation == "eh") {
		if (offset > end || end - offset < 8) return std::nullopt;
		offset += 8;
	}
	if (!ReadUleb(bytes.first(end), offset) || !ReadSleb(bytes.first(end), offset))
		return std::nullopt;
	if (version == 1) {
		if (offset >= end) return std::nullopt;
		++offset;
	} else if (!ReadUleb(bytes.first(end), offset)) {
		return std::nullopt;
	}

	Cie cie{};
	if (augmentation.starts_with('z')) {
		cie.has_augmentation_length = true;
		const auto length = ReadUleb(bytes.first(end), offset);
		if (!length || *length > end - offset) return std::nullopt;
		const auto augmentation_end = offset + static_cast<std::size_t>(*length);
		for (const auto item : augmentation.substr(1)) {
			switch (item) {
			case 'L':
				if (offset >= augmentation_end) return std::nullopt;
				++offset;
				break;
			case 'R':
				if (offset >= augmentation_end) return std::nullopt;
				cie.fde_encoding = static_cast<unsigned char>(bytes[offset++]);
				break;
			case 'P': {
				if (offset >= augmentation_end) return std::nullopt;
				const auto encoding = static_cast<unsigned char>(bytes[offset++]);
				// The personality value is not needed for entry discovery. Ignore
				// its indirection bit while consuming the encoded field width.
				if (!ReadEncoded(bytes.first(augmentation_end), offset,
					static_cast<std::uint8_t>(encoding & ~0x80),
					section_address)) return std::nullopt;
				break;
			}
			case 'S':
				break;
			default:
				return std::nullopt;
			}
		}
		if (offset > augmentation_end) return std::nullopt;
		offset = augmentation_end;
	} else if (!augmentation.empty() && augmentation != "eh") {
		return std::nullopt;
	}
	if (offset > end) return std::nullopt;
	return cie;
}

}  // namespace unwind_detail

// Read function extents from .eh_frame FDEs. Unsupported pointer encodings,
// indirect encodings, malformed records, and ranges outside executable ELF
// sections are ignored. This metadata only expands static entry discovery; it
// never authorizes bytes outside a verified executable section.
inline std::vector<std::pair<std::uint64_t, std::uint64_t>> ReadEhFrameFunctionRanges(
		std::span<const char> bytes, std::uint64_t section_address,
		std::span<const ElfExecutableRange> executable_ranges) {
	using namespace unwind_detail;
	std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
	std::unordered_map<std::size_t, Cie> cies;
	std::size_t offset = 0;
	while (offset <= bytes.size() && bytes.size() - offset >= 4) {
		const auto record_start = offset;
		const auto length32 = ReadUnsigned(bytes, offset, 4);
		if (!length32) break;
		if (*length32 == 0) break;
		std::uint64_t record_length = *length32;
		std::size_t id_width = 4;
		if (*length32 == 0xffffffffu) {
			const auto extended = ReadUnsigned(bytes, offset, 8);
			if (!extended) break;
			record_length = *extended;
			id_width = 8;
		}
		if (record_length < id_width || record_length > bytes.size() - offset)
			break;
		const auto record_end = offset + static_cast<std::size_t>(record_length);
		const auto id_field = offset;
		const auto id = ReadUnsigned(bytes, offset, id_width);
		if (!id) break;
		if (*id == 0) {
			if (const auto cie = ReadCie(bytes, offset, record_end, section_address))
				cies.emplace(record_start, *cie);
			offset = record_end;
			continue;
		}

		// In .eh_frame, the FDE's CIE pointer is a backward offset from the
		// address of its own ID field, not an absolute section offset.
		if (*id > id_field) {
			offset = record_end;
			continue;
		}
		const auto cie_offset = id_field - static_cast<std::size_t>(*id);
		const auto cie_entry = cies.find(cie_offset);
		if (cie_entry == cies.end()) {
			offset = record_end;
			continue;
		}
		const auto& cie = cie_entry->second;
		const auto encoding = cie.fde_encoding;
		const auto initial_location = ReadEncoded(bytes.first(record_end), offset,
			encoding, section_address);
		const auto range = ReadEncoded(bytes.first(record_end), offset,
			static_cast<std::uint8_t>(encoding & 0x0f), section_address, true);
		if (!initial_location || !range || *initial_location > UINT64_MAX - *range) {
			offset = record_end;
			continue;
		}
		if (cie.has_augmentation_length) {
			const auto augmentation_length = ReadUleb(bytes.first(record_end), offset);
			if (!augmentation_length || *augmentation_length > record_end - offset) {
				offset = record_end;
				continue;
			}
			offset += static_cast<std::size_t>(*augmentation_length);
		}
		const auto end = *initial_location + *range;
		const bool executable = std::ranges::any_of(executable_ranges,
			[&](const ElfExecutableRange& range) {
				return *initial_location >= range.begin && end <= range.end;
			});
		if (executable)
			ranges.emplace_back(*initial_location, end);
		offset = record_end;
	}
	return ranges;
}

// Section headers are optional in ELF. When they are absent (or .eh_frame
// cannot be located by name), recover the unwind section through
// PT_GNU_EH_FRAME and its encoded .eh_frame pointer, then bound the scan to
// the containing file-backed PT_LOAD segment.
inline std::vector<std::pair<std::uint64_t, std::uint64_t>>
ReadEhFrameFunctionRangesFromProgramHeaders(std::span<const char> elf) {
	using namespace unwind_detail;
	if (elf.size() < 64 || elf[0] != '\x7f' || elf[1] != 'E' ||
		elf[2] != 'L' || elf[3] != 'F' ||
		static_cast<unsigned char>(elf[4]) != 2 ||
		static_cast<unsigned char>(elf[5]) != 1)
		return {};
	std::size_t phoff_offset = 32;
	std::size_t phentsize_offset = 54;
	std::size_t phnum_offset = 56;
	const auto phoff = ReadUnsigned(elf, phoff_offset, 8);
	const auto phentsize = ReadUnsigned(elf, phentsize_offset, 2);
	const auto phnum = ReadUnsigned(elf, phnum_offset, 2);
	if (!phoff || !phentsize || !phnum || *phentsize != 56 ||
		!*phnum || *phnum == 0xffff || *phoff > elf.size() ||
		*phnum > (elf.size() - *phoff) / *phentsize)
		return {};

	struct LoadSegment {
		std::uint64_t file_offset;
		std::uint64_t virtual_address;
		std::uint64_t file_size;
		std::uint64_t memory_size;
		std::uint32_t flags;
	};
	std::vector<LoadSegment> loads;
	std::optional<LoadSegment> unwind_header;
	for (std::uint64_t index = 0; index < *phnum; ++index) {
		const auto entry = static_cast<std::size_t>(*phoff + index * *phentsize);
		std::size_t field = entry;
		const auto type = ReadUnsigned(elf, field, 4);
		const auto flags = ReadUnsigned(elf, field, 4);
		const auto file_offset = ReadUnsigned(elf, field, 8);
		const auto virtual_address = ReadUnsigned(elf, field, 8);
		field += 8; // p_paddr
		const auto file_size = ReadUnsigned(elf, field, 8);
		const auto memory_size = ReadUnsigned(elf, field, 8);
		if (!type || !flags || !file_offset || !virtual_address ||
			!file_size || !memory_size || *file_offset > elf.size() ||
			*file_size > elf.size() - *file_offset ||
			*virtual_address > UINT64_MAX - *memory_size)
			return {};
		const LoadSegment segment{*file_offset, *virtual_address,
			*file_size, *memory_size, static_cast<std::uint32_t>(*flags)};
		if (*type == 1) loads.push_back(segment);
		else if (*type == 0x6474e550) unwind_header = segment;
	}
	if (!unwind_header || unwind_header->file_size < 4) return {};

	const auto header = elf.subspan(static_cast<std::size_t>(unwind_header->file_offset),
		static_cast<std::size_t>(unwind_header->file_size));
	if (static_cast<unsigned char>(header[0]) != 1) return {};
	const auto pointer_encoding = static_cast<std::uint8_t>(header[1]);
	const auto count_encoding = static_cast<std::uint8_t>(header[2]);
	std::size_t encoded_offset = 4;
	const auto eh_frame_address = ReadEncoded(header, encoded_offset,
		pointer_encoding, unwind_header->virtual_address);
	const auto fde_count = ReadEncoded(header, encoded_offset, count_encoding,
		unwind_header->virtual_address);
	if (!eh_frame_address || !fde_count || !*fde_count) return {};

	std::vector<ElfExecutableRange> executable_ranges;
	for (const auto& load : loads) {
		if ((load.flags & 1) && load.memory_size)
			executable_ranges.push_back({load.virtual_address,
				load.virtual_address + load.memory_size});
	}
	for (const auto& load : loads) {
		if (*eh_frame_address < load.virtual_address ||
			*eh_frame_address - load.virtual_address >= load.file_size)
			continue;
		const auto relative = *eh_frame_address - load.virtual_address;
		const auto file_offset = load.file_offset + relative;
		const auto remaining = load.file_size - relative;
		return ReadEhFrameFunctionRanges(
			elf.subspan(static_cast<std::size_t>(file_offset),
				static_cast<std::size_t>(remaining)),
			*eh_frame_address, executable_ranges);
	}
	return {};
}

}  // namespace winand::elf::detail
