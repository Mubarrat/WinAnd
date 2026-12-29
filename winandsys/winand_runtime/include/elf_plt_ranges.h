#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace winand::elf::detail {

namespace plt_detail {

inline bool ReadRange(std::span<const char> bytes, std::uint64_t offset,
		std::uint64_t length, std::span<const char>& result) noexcept {
	if (offset > bytes.size() || length > bytes.size() - offset) return false;
	result = bytes.subspan(static_cast<std::size_t>(offset),
		static_cast<std::size_t>(length));
	return true;
}

inline std::uint64_t Read(std::span<const char> bytes,
		std::size_t offset, std::size_t width) noexcept {
	std::uint64_t value = 0;
	for (std::size_t index = 0; index < width; ++index)
		value |= static_cast<std::uint64_t>(
			static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
	return value;
}

struct LoadSegment {
	std::uint64_t file_offset = 0;
	std::uint64_t virtual_address = 0;
	std::uint64_t file_size = 0;
	std::uint32_t flags = 0;
};

inline bool MapVirtualRange(std::span<const LoadSegment> loads,
		std::uint64_t address, std::uint64_t size,
		std::uint64_t& file_offset, bool require_executable = false) noexcept {
	for (const auto& load : loads) {
		if (require_executable && !(load.flags & 1)) continue;
		if (address < load.virtual_address) continue;
		const auto displacement = address - load.virtual_address;
		if (displacement > load.file_size || size > load.file_size - displacement)
			continue;
		if (load.file_offset > UINT64_MAX - displacement) return false;
		file_offset = load.file_offset + displacement;
		return true;
	}
	return false;
}

inline bool AddSigned(std::uint64_t base, std::int32_t displacement,
		std::uint64_t& result) noexcept {
	if (displacement >= 0) {
		const auto delta = static_cast<std::uint32_t>(displacement);
		if (base > UINT64_MAX - delta) return false;
		result = base + delta;
		return true;
	}
	const auto delta = static_cast<std::uint64_t>(-
		static_cast<std::int64_t>(displacement));
	if (base < delta) return false;
	result = base - delta;
	return true;
}

} // namespace plt_detail

// Discover x86-64 PLT entry extents without relying on section headers. This
// is intentionally conservative: a candidate must be an executable RIP-
// relative indirect jump whose destination is a verified dynamic-relocation GOT slot.
// The returned ranges are entry-sized, not whole executable segments.
inline std::vector<std::pair<std::uint64_t, std::uint64_t>>
ReadPltFunctionRangesFromProgramHeaders(std::span<const char> elf) {
	using namespace plt_detail;
	std::vector<std::pair<std::uint64_t, std::uint64_t>> result;
	if (elf.size() < 64 ||
		std::memcmp(elf.data(), "\x7f" "ELF", 4) != 0 ||
		static_cast<unsigned char>(elf[4]) != 2 ||
		static_cast<unsigned char>(elf[5]) != 1 ||
		Read(elf, 16, 2) != 3 || Read(elf, 18, 2) != 62 ||
		Read(elf, 20, 4) != 1)
		return result;

	const auto phoff = Read(elf, 32, 8);
	const auto phentsize = Read(elf, 54, 2);
	const auto phnum = Read(elf, 56, 2);
	if (!phoff || phentsize != 56 || !phnum || phoff > elf.size() ||
		phnum > (elf.size() - phoff) / phentsize)
		return result;

	std::vector<LoadSegment> loads;
	std::span<const char> dynamic;
	std::uint64_t dynamic_address = 0;
	std::uint64_t dynamic_file_offset = 0;
	bool dynamic_found = false;
	for (std::uint64_t index = 0; index < phnum; ++index) {
		const auto header = static_cast<std::size_t>(phoff + index * phentsize);
		const auto type = Read(elf, header, 4);
		const auto flags = static_cast<std::uint32_t>(Read(elf, header + 4, 4));
		const auto offset = Read(elf, header + 8, 8);
		const auto address = Read(elf, header + 16, 8);
		const auto file_size = Read(elf, header + 32, 8);
		const auto memory_size = Read(elf, header + 40, 8);
		if (type == 1) {
			if (file_size > memory_size || offset > elf.size() ||
				file_size > elf.size() - offset ||
				address > UINT64_MAX - file_size)
				return {};
			loads.push_back({offset, address, file_size, flags});
		} else if (type == 2) {
			if (file_size > memory_size || dynamic_found ||
				!ReadRange(elf, offset, file_size, dynamic)) return {};
			dynamic_address = address;
			dynamic_file_offset = offset;
			dynamic_found = true;
		}
	}
	std::uint64_t mapped_dynamic_offset = 0;
	if (!dynamic_found || dynamic.empty() || dynamic.size() % 16 ||
		!MapVirtualRange(loads, dynamic_address, dynamic.size(), mapped_dynamic_offset) ||
		mapped_dynamic_offset != dynamic_file_offset)
		return result;

	std::uint64_t jmprel = 0;
	std::uint64_t pltrelsz = 0;
	std::uint64_t pltrel = 0;
	std::uint64_t rela = 0;
	std::uint64_t relasz = 0;
	std::uint64_t relaent = 0;
	bool seen_jmprel = false;
	bool seen_pltrelsz = false;
	bool seen_pltrel = false;
	bool seen_rela = false;
	bool seen_relasz = false;
	bool seen_relaent = false;
	bool terminated = false;
	for (std::size_t offset = 0; offset < dynamic.size(); offset += 16) {
		const auto tag = Read(dynamic, offset, 8);
		const auto value = Read(dynamic, offset + 8, 8);
		if (tag == 0) {
			terminated = true;
			break;
		}
		switch (tag) {
		case 2:
			if (seen_pltrelsz) return {};
			seen_pltrelsz = true;
			pltrelsz = value;
			break;
		case 7:
			if (seen_rela) return {};
			seen_rela = true;
			rela = value;
			break;
		case 8:
			if (seen_relasz) return {};
			seen_relasz = true;
			relasz = value;
			break;
		case 9:
			if (seen_relaent) return {};
			seen_relaent = true;
			relaent = value;
			break;
		case 20:
			if (seen_pltrel) return {};
			seen_pltrel = true;
			pltrel = value;
			break;
		case 23:
			if (seen_jmprel) return {};
			seen_jmprel = true;
			jmprel = value;
			break;
		default: break;
		}
	}
	if (!terminated) return result;
	const bool has_plt_relocations = seen_jmprel || seen_pltrelsz || seen_pltrel;
	// Android packed RELA can retain DT_RELAENT without a plain DT_RELA
	// table. The independent DT_JMPREL table still contains Elf64_Rela slots.
	if (seen_relaent && relaent != 24) return {};
	const bool has_regular_relocations = seen_rela || seen_relasz;
	const bool valid_plt_metadata = !has_plt_relocations ||
		(seen_jmprel && seen_pltrelsz && seen_pltrel && pltrel == 7 &&
		pltrelsz % 24 == 0 && (!pltrelsz || jmprel));
	const bool valid_regular_metadata = !has_regular_relocations ||
		(seen_rela && seen_relasz && seen_relaent && relaent == 24 &&
		relasz % 24 == 0 && (!relasz || rela));
	if ((!has_plt_relocations && !has_regular_relocations) ||
		!valid_plt_metadata || !valid_regular_metadata)
		return result;

	std::vector<std::uint64_t> got_slots;
	const auto collect_relocation_slots = [&](std::uint64_t table_address,
			std::uint64_t table_size, bool is_plt_table) {
		if (!table_size) return true;
		std::uint64_t table_offset = 0;
		if (!MapVirtualRange(loads, table_address, table_size, table_offset))
			return false;
		std::span<const char> relocations;
		if (!ReadRange(elf, table_offset, table_size, relocations)) return false;
		for (std::size_t offset = 0; offset < relocations.size(); offset += 24) {
			const auto slot = Read(relocations, offset, 8);
			const auto info = Read(relocations, offset + 8, 8);
			const auto type = static_cast<std::uint32_t>(info);
			const auto symbol = info >> 32;
			const bool supported = is_plt_table
				? (type == 7 || type == 37)
				: (type == 6 || type == 37);
			if (!supported) continue;
			if ((type == 37 && symbol) || (type != 37 && !symbol)) return false;
			std::uint64_t slot_file_offset = 0;
			if (!MapVirtualRange(loads, slot, 8, slot_file_offset)) return false;
			got_slots.push_back(slot);
		}
		return true;
	};
	if (has_plt_relocations &&
		!collect_relocation_slots(jmprel, pltrelsz, true))
		return result;
	if (has_regular_relocations &&
		!collect_relocation_slots(rela, relasz, false))
		return result;
	if (got_slots.empty()) return result;
	std::ranges::sort(got_slots);
	got_slots.erase(std::unique(got_slots.begin(), got_slots.end()), got_slots.end());

	constexpr std::uint64_t kMaximumExecutableScan = 128ull * 1024 * 1024;
	std::uint64_t executable_scan_size = 0;
	for (const auto& load : loads) {
		if (!(load.flags & 1)) continue;
		if (load.file_size > kMaximumExecutableScan - executable_scan_size)
			return {};
		executable_scan_size += load.file_size;
	}
	for (const auto& load : loads) {
		if (!(load.flags & 1) || load.file_size < 6) continue;
		const auto code = elf.subspan(static_cast<std::size_t>(load.file_offset),
			static_cast<std::size_t>(load.file_size));
		for (std::size_t offset = 0; offset < code.size(); ++offset) {
			const bool bnd_prefix = static_cast<unsigned char>(code[offset]) == 0xf2;
			if (!bnd_prefix && offset &&
				static_cast<unsigned char>(code[offset - 1]) == 0xf2)
				continue;
			const std::size_t branch_offset = offset + (bnd_prefix ? 1 : 0);
			if (branch_offset > code.size() || code.size() - branch_offset < 6 ||
				static_cast<unsigned char>(code[branch_offset]) != 0xff ||
				static_cast<unsigned char>(code[branch_offset + 1]) != 0x25)
				continue;
			const std::size_t branch_size = 6;
			std::int32_t displacement = 0;
			std::memcpy(&displacement, code.data() + branch_offset + 2,
				sizeof(displacement));
			if (load.virtual_address > UINT64_MAX - branch_offset - branch_size) continue;
			std::uint64_t target = 0;
			if (!AddSigned(load.virtual_address + branch_offset + branch_size,
				displacement, target) ||
				!std::binary_search(got_slots.begin(), got_slots.end(), target))
				continue;

			std::size_t entry_offset = offset;
			std::size_t entry_size = (branch_offset - entry_offset) + branch_size;
			const std::size_t endbr_prefix_size = bnd_prefix ? 5 : 4;
			if (branch_offset >= endbr_prefix_size &&
				static_cast<unsigned char>(code[branch_offset - endbr_prefix_size]) == 0xf3 &&
				static_cast<unsigned char>(code[branch_offset - endbr_prefix_size + 1]) == 0x0f &&
				static_cast<unsigned char>(code[branch_offset - endbr_prefix_size + 2]) == 0x1e &&
				static_cast<unsigned char>(code[branch_offset - endbr_prefix_size + 3]) == 0xfa &&
				(!bnd_prefix || static_cast<unsigned char>(code[branch_offset - 1]) == 0xf2)) {
				entry_offset = branch_offset - endbr_prefix_size;
				entry_size = endbr_prefix_size + branch_size;
			}
			const auto suffix = branch_offset + branch_size;
			if (suffix <= code.size() && code.size() - suffix >= 10 &&
				static_cast<unsigned char>(code[suffix]) == 0x68 &&
				static_cast<unsigned char>(code[suffix + 5]) == 0xe9) {
				const auto total_size = suffix + 10 - entry_offset;
				const auto resolver_branch = suffix + 5;
				std::int32_t resolver_displacement = 0;
				std::memcpy(&resolver_displacement, code.data() + resolver_branch + 1,
					sizeof(resolver_displacement));
				if (load.virtual_address > UINT64_MAX - entry_offset - total_size)
					continue;
				std::uint64_t resolver_target = 0;
				if (!AddSigned(load.virtual_address + entry_offset + total_size,
						resolver_displacement, resolver_target))
					continue;
				std::uint64_t resolver_file_offset = 0;
				if (!MapVirtualRange(loads, resolver_target, 1, resolver_file_offset, true))
					continue;
				entry_size = total_size;
			}
			if (entry_offset > code.size() || entry_size > code.size() - entry_offset ||
				load.virtual_address > UINT64_MAX - entry_offset ||
				load.virtual_address + entry_offset > UINT64_MAX - entry_size)
				continue;
			result.emplace_back(load.virtual_address + entry_offset,
				load.virtual_address + entry_offset + entry_size);
		}
	}
	std::ranges::sort(result);
	result.erase(std::unique(result.begin(), result.end()), result.end());
	return result;
}

} // namespace winand::elf::detail
