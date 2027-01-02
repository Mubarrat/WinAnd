#pragma once

#include "elf_unwind_ranges.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace winand::elf::detail {

struct EhFrameCfiProgram final {
	std::uint64_t function_begin = 0;
	std::uint64_t function_end = 0;
	std::uint64_t code_alignment = 1;
	std::int64_t data_alignment = 0;
	std::uint64_t return_register = 0;
	std::vector<char> cie_instructions;
	std::vector<char> fde_instructions;
	bool has_personality_augmentation = false;
	bool has_lsda_encoding = false;
	bool has_fde_augmentation = false;
	bool has_signal_frame = false;
	bool has_legacy_eh_augmentation = false;

	// Bundle readers borrow these streams from the sealed metadata view;
	// ELF parsers and shadow rewriters continue to own editable streams.
	std::span<const char> mapped_cie;
	std::span<const char> mapped_fde;

	std::span<const char> CieBytes() const noexcept {
		return mapped_cie.empty() ? std::span<const char>(cie_instructions) : mapped_cie;
	}
	std::span<const char> FdeBytes() const noexcept {
		return mapped_fde.empty() ? std::span<const char>(fde_instructions) : mapped_fde;
	}
};

struct EhFrameCfiOperation final {
	std::uint64_t guest_pc = 0;
	std::uint8_t opcode = 0;
	bool changes_location = false;
	std::vector<char> encoding;
};

struct EhFrameShadowPcMapping final {
	std::size_t shadow_offset = 0;
	std::size_t shadow_length = 0;
	std::size_t guest_offset = 0;
	std::size_t guest_length = 0;
	bool linear = false;
	bool continuation = false;
};

struct EhFrameMappedCfiOperation final {
	std::uint64_t guest_pc = 0;
	std::size_t shadow_offset = 0;
	std::uint8_t opcode = 0;
	bool changes_location = false;
	std::vector<char> encoding;
};

namespace cfi_detail {

inline bool AddScaled(std::uint64_t current, std::uint64_t delta,
		std::uint64_t alignment, std::uint64_t limit,
		std::uint64_t& result) noexcept {
	if (alignment && delta > UINT64_MAX / alignment) return false;
	const auto amount = delta * alignment;
	if (current > UINT64_MAX - amount) return false;
	result = current + amount;
	return result <= limit;
}

inline bool ReadBlock(std::span<const char> bytes, std::size_t& offset,
		std::size_t end) noexcept {
	const auto length = unwind_detail::ReadUleb(bytes.first(end), offset);
	if (!length || *length > end - offset) return false;
	offset += static_cast<std::size_t>(*length);
	return true;
}

template<typename Emit>
inline bool VisitOperations(std::span<const char> bytes,
		std::uint64_t initial_pc, std::uint64_t function_end,
		std::uint64_t code_alignment, Emit&& emit) {
	using namespace unwind_detail;
	std::size_t offset = 0;
	std::uint64_t pc = initial_pc;
	while (offset < bytes.size()) {
		const auto begin = offset;
		const auto opcode = static_cast<std::uint8_t>(bytes[offset++]);
		const auto primary = opcode & 0xc0;
		bool changes_location = false;
		if (primary == 0x40) {
			if (!AddScaled(pc, opcode & 0x3f, code_alignment,
					function_end, pc)) return false;
			changes_location = true;
		} else if (primary == 0x80) {
			if (!ReadUleb(bytes, offset)) return false;
		} else if (primary == 0xc0) {
			// DW_CFA_restore has no operand.
		} else {
			switch (opcode) {
			case 0x00: // DW_CFA_nop
				break;
			case 0x01: { // DW_CFA_set_loc (DWARF64 address size is 8)
				const auto location = ReadUnsigned(bytes, offset, 8);
				if (!location || *location < pc || *location > function_end)
					return false;
				pc = *location;
				changes_location = true;
				break;
			}
			case 0x02: case 0x03: case 0x04: { // advance_loc1/2/4
				const auto width = opcode == 0x02 ? 1 : opcode == 0x03 ? 2 : 4;
				const auto delta = ReadUnsigned(bytes, offset, width);
				if (!delta || !AddScaled(pc, *delta, code_alignment,
						function_end, pc)) return false;
				changes_location = true;
				break;
			}
			case 0x05: // offset_extended
			case 0x11: // offset_extended_sf
			case 0x14: // val_offset
			case 0x15: // val_offset_sf
			case 0x2f: // GNU_negative_offset_extended
				if (!ReadUleb(bytes, offset)) return false;
				if (opcode == 0x11 || opcode == 0x15) {
					if (!ReadSleb(bytes, offset)) return false;
				} else if (!ReadUleb(bytes, offset)) return false;
				break;
			case 0x06: case 0x07: case 0x08: case 0x0d:
			case 0x0e: case 0x0c: // restore/undefined/same/register/CFA operands
				if (!ReadUleb(bytes, offset)) return false;
				if (opcode == 0x0c && !ReadUleb(bytes, offset)) return false;
				break;
			case 0x09: // register
				if (!ReadUleb(bytes, offset) || !ReadUleb(bytes, offset)) return false;
				break;
			case 0x0a: case 0x0b: // remember_state / restore_state
				break;
			case 0x0f: // def_cfa_expression
			case 0x10: // expression
			case 0x16: // val_expression
				if (opcode != 0x0f && !ReadUleb(bytes, offset)) return false;
				if (!ReadBlock(bytes, offset, bytes.size())) return false;
				break;
			case 0x12: // def_cfa_sf
				if (!ReadUleb(bytes, offset) || !ReadSleb(bytes, offset)) return false;
				break;
			case 0x13: // def_cfa_offset_sf
				if (!ReadSleb(bytes, offset)) return false;
				break;
			case 0x2e: // GNU_args_size
				if (!ReadUleb(bytes, offset)) return false;
				break;
			default:
				return false;
			}
		}
		if (!emit(pc, opcode, changes_location,
				bytes.subspan(begin, offset - begin))) return false;
	}
	return true;
}

inline bool ValidateOperations(std::span<const char> bytes,
		std::uint64_t initial_pc, std::uint64_t function_end,
		std::uint64_t code_alignment) {
	return VisitOperations(bytes, initial_pc, function_end, code_alignment,
		[](std::uint64_t, std::uint8_t, bool, std::span<const char>) {
			return true;
		});
}

inline bool DecodeOperations(std::span<const char> bytes,
		std::uint64_t initial_pc, std::uint64_t function_end,
		std::uint64_t code_alignment,
		std::vector<EhFrameCfiOperation>& result) {
	return VisitOperations(bytes, initial_pc, function_end, code_alignment,
		[&](std::uint64_t pc, std::uint8_t opcode, bool changes_location,
				std::span<const char> encoding) {
			result.push_back({pc, opcode, changes_location,
				std::vector<char>(encoding.begin(), encoding.end())});
			return true;
		});
}

inline bool ReadDetailedCie(std::span<const char> bytes,
		std::size_t content, std::size_t end,
		std::uint64_t section_address, unwind_detail::Cie& cie,
		std::uint64_t& code_alignment, std::int64_t& data_alignment,
		std::uint64_t& return_register, std::size_t& instructions,
		bool& has_personality, bool& has_lsda, bool& has_signal_frame,
		bool& has_legacy_eh) noexcept {
	std::size_t offset = content;
	if (offset >= end) return false;
	const auto version = static_cast<unsigned char>(bytes[offset++]);
	if (version != 1 && version != 3 && version != 4) return false;
	const auto augmentation_begin = offset;
	while (offset < end && bytes[offset] != '\0') ++offset;
	if (offset == end) return false;
	const std::string_view augmentation(bytes.data() + augmentation_begin,
		offset - augmentation_begin);
	++offset;
	if (version == 4) {
		if (end - offset < 2 || static_cast<unsigned char>(bytes[offset]) != 8 ||
			static_cast<unsigned char>(bytes[offset + 1]) != 0) return false;
		offset += 2;
	}
	if (augmentation == "eh") {
		has_legacy_eh = true;
		if (end - offset < 8) return false;
		offset += 8;
	}
	const auto code = unwind_detail::ReadUleb(bytes.first(end), offset);
	const auto data = unwind_detail::ReadSleb(bytes.first(end), offset);
	if (!code || !*code || !data) return false;
	code_alignment = *code;
	data_alignment = *data;
	if (version == 1) {
		if (offset >= end) return false;
		return_register = static_cast<unsigned char>(bytes[offset++]);
	} else {
		const auto reg = unwind_detail::ReadUleb(bytes.first(end), offset);
		if (!reg) return false;
		return_register = *reg;
	}
	if (augmentation.starts_with('z')) {
		const auto length = unwind_detail::ReadUleb(bytes.first(end), offset);
		if (!length || *length > end - offset) return false;
		const auto augmentation_end = offset + static_cast<std::size_t>(*length);
		for (const auto item : augmentation.substr(1)) {
			switch (item) {
			case 'L':
				if (offset >= augmentation_end) return false;
				++offset;
				has_lsda = true;
				break;
			case 'R':
				if (offset >= augmentation_end) return false;
				cie.fde_encoding = static_cast<std::uint8_t>(bytes[offset++]);
				break;
			case 'P': {
				has_personality = true;
				if (offset >= augmentation_end) return false;
				const auto encoding = static_cast<std::uint8_t>(bytes[offset++]);
				if (!unwind_detail::ReadEncoded(bytes.first(augmentation_end),
					offset, static_cast<std::uint8_t>(encoding & ~0x80),
					section_address)) return false;
				break;
			}
			case 'S': has_signal_frame = true; break;
			default: return false;
			}
		}
		if (offset > augmentation_end) return false;
		offset = augmentation_end;
	} else if (!augmentation.empty() && augmentation != "eh") return false;
	cie.has_augmentation_length = augmentation.starts_with('z');
	instructions = offset;
	return true;
}

inline bool ValidateMappings(std::span<const EhFrameShadowPcMapping> mappings) noexcept {
	std::size_t previous_guest_end = 0;
	std::size_t previous_shadow_end = 0;
	bool first = true;
	for (const auto& mapping : mappings) {
		if (!mapping.shadow_length ||
			mapping.shadow_offset > SIZE_MAX - mapping.shadow_length ||
			(mapping.continuation ? mapping.guest_length != 0 : !mapping.guest_length) ||
			mapping.guest_offset > SIZE_MAX - mapping.guest_length ||
			(mapping.linear && mapping.shadow_length != mapping.guest_length)) return false;
		if (!first && (mapping.shadow_offset < previous_shadow_end ||
			mapping.guest_offset < previous_guest_end)) return false;
		if (!mapping.continuation) previous_guest_end = mapping.guest_offset + mapping.guest_length;
		previous_shadow_end = mapping.shadow_offset + mapping.shadow_length;
		first = false;
	}
	return true;
}

inline bool MapGuestOffsetToShadow(std::span<const EhFrameShadowPcMapping> mappings,
		std::size_t guest_offset, std::size_t& shadow_offset) noexcept {
	if (!ValidateMappings(mappings)) return false;
	for (const auto& mapping : mappings) {
		if (mapping.continuation) continue;
		if (guest_offset < mapping.guest_offset ||
			guest_offset - mapping.guest_offset >= mapping.guest_length) continue;
		const auto within = guest_offset - mapping.guest_offset;
		if (within && !mapping.linear) return false;
		if (within > SIZE_MAX - mapping.shadow_offset) return false;
		shadow_offset = mapping.shadow_offset + (mapping.linear ? within : 0);
		return true;
	}
	if (!mappings.empty()) {
		const auto& last = mappings.back();
		if (!last.continuation && guest_offset == last.guest_offset + last.guest_length &&
			last.shadow_offset <= SIZE_MAX - last.shadow_length) {
			shadow_offset = last.shadow_offset + last.shadow_length;
			return true;
		}
	}
	for (const auto& mapping : mappings) {
		if (mapping.continuation && guest_offset == mapping.guest_offset) {
			shadow_offset = mapping.shadow_offset;
			return true;
		}
	}
	return false;
}

} // namespace cfi_detail

inline std::vector<EhFrameCfiProgram> ReadEhFrameCfiPrograms(
		std::span<const char> bytes, std::uint64_t section_address,
		std::span<const ElfExecutableRange> executable_ranges) {
	using namespace unwind_detail;
	struct DetailedCie {
		Cie cie;
		std::uint64_t code_alignment;
		std::int64_t data_alignment;
		std::uint64_t return_register;
		std::size_t instructions;
		std::size_t end;
		bool instructions_valid;
		bool has_personality;
		bool has_lsda;
		bool has_signal_frame;
		bool has_legacy_eh;
	};
	std::vector<EhFrameCfiProgram> result;
	std::unordered_map<std::size_t, DetailedCie> cies;
	std::size_t offset = 0;
	while (offset <= bytes.size() && bytes.size() - offset >= 4) {
		const auto record_start = offset;
		const auto length32 = ReadUnsigned(bytes, offset, 4);
		if (!length32 || !*length32) break;
		std::uint64_t record_length = *length32;
		std::size_t id_width = 4;
		if (*length32 == 0xffffffffu) {
			const auto extended = ReadUnsigned(bytes, offset, 8);
			if (!extended) break;
			record_length = *extended;
			id_width = 8;
		}
		if (record_length < id_width || record_length > bytes.size() - offset) break;
		const auto record_end = offset + static_cast<std::size_t>(record_length);
		const auto id_field = offset;
		const auto id = ReadUnsigned(bytes, offset, id_width);
		if (!id) break;
		if (!*id) {
			DetailedCie detail{};
			if (cfi_detail::ReadDetailedCie(bytes, offset, record_end,
				section_address, detail.cie, detail.code_alignment,
				detail.data_alignment, detail.return_register, detail.instructions,
				detail.has_personality, detail.has_lsda, detail.has_signal_frame,
				detail.has_legacy_eh)) {
				detail.end = record_end;
				detail.instructions_valid = detail.instructions <= detail.end &&
					cfi_detail::ValidateOperations(
						bytes.subspan(detail.instructions, detail.end - detail.instructions),
						0, 0, detail.code_alignment);
				if (detail.instructions_valid)
					cies.emplace(record_start, detail);
			}
			offset = record_end;
			continue;
		}
		if (*id > id_field) { offset = record_end; continue; }
		const auto cie_offset = id_field - static_cast<std::size_t>(*id);
		const auto found = cies.find(cie_offset);
		if (found == cies.end()) { offset = record_end; continue; }
		const auto& cie = found->second;
		const auto initial = ReadEncoded(bytes.first(record_end), offset,
			cie.cie.fde_encoding, section_address);
		const auto range = ReadEncoded(bytes.first(record_end), offset,
			static_cast<std::uint8_t>(cie.cie.fde_encoding & 0x0f),
			section_address, true);
		if (!initial || !range || *initial > UINT64_MAX - *range) {
			offset = record_end;
			continue;
		}
		bool has_fde_augmentation = false;
		if (cie.cie.has_augmentation_length) {
			const auto length = ReadUleb(bytes.first(record_end), offset);
			if (!length || *length > record_end - offset) {
				offset = record_end;
				continue;
			}
			has_fde_augmentation = *length != 0;
			offset += static_cast<std::size_t>(*length);
		}
		const auto end = *initial + *range;
		const bool executable = std::ranges::any_of(executable_ranges,
			[&](const ElfExecutableRange& range) {
				return *initial >= range.begin && end <= range.end;
			});
		if (executable) {
			const auto fde_bytes = bytes.subspan(offset, record_end - offset);
			// Validate in place. Materializing an operation vector (and a separate
			// byte vector for every operation) for every FDE made framework bundle
			// restore allocate millions of short-lived objects. CIE programs are
			// immutable and were validated once when their record was encountered.
			if (!cie.instructions_valid ||
				!cfi_detail::ValidateOperations(fde_bytes, *initial, end,
					cie.code_alignment)) {
				offset = record_end;
				continue;
			}
			EhFrameCfiProgram program{};
			program.function_begin = *initial;
			program.function_end = end;
			program.code_alignment = cie.code_alignment;
			program.data_alignment = cie.data_alignment;
			program.return_register = cie.return_register;
			if (cie.instructions > cie.end) { offset = record_end; continue; }
			program.cie_instructions.assign(
				bytes.begin() + static_cast<std::ptrdiff_t>(cie.instructions),
				bytes.begin() + static_cast<std::ptrdiff_t>(cie.end));
			program.fde_instructions.assign(
				bytes.begin() + static_cast<std::ptrdiff_t>(offset),
				bytes.begin() + static_cast<std::ptrdiff_t>(record_end));
			program.has_personality_augmentation = cie.has_personality;
			program.has_lsda_encoding = cie.has_lsda;
			program.has_fde_augmentation = has_fde_augmentation;
			program.has_signal_frame = cie.has_signal_frame;
			program.has_legacy_eh_augmentation = cie.has_legacy_eh;
			result.push_back(std::move(program));
		}
		offset = record_end;
	}
	return result;
}

inline std::optional<std::vector<EhFrameCfiOperation>> DecodeEhFrameCfiOperations(
		std::span<const char> instructions, std::uint64_t initial_pc,
		std::uint64_t function_end, std::uint64_t code_alignment) {
	std::vector<EhFrameCfiOperation> result;
	if (!code_alignment || initial_pc > function_end ||
		!cfi_detail::DecodeOperations(instructions, initial_pc, function_end,
			code_alignment, result)) return std::nullopt;
	return result;
}

inline std::optional<std::vector<EhFrameMappedCfiOperation>> MapEhFrameCfiToShadow(
		std::span<const EhFrameCfiOperation> operations,
		std::uint64_t guest_function_begin,
		std::span<const EhFrameShadowPcMapping> mappings) {
	std::vector<EhFrameMappedCfiOperation> result;
	result.reserve(operations.size());
	std::uint64_t previous_pc = guest_function_begin;
	for (const auto& operation : operations) {
		if (operation.guest_pc < previous_pc ||
			operation.guest_pc < guest_function_begin ||
			operation.guest_pc - guest_function_begin > SIZE_MAX) return std::nullopt;
		std::size_t shadow_offset = 0;
		if (!cfi_detail::MapGuestOffsetToShadow(mappings,
				static_cast<std::size_t>(operation.guest_pc - guest_function_begin),
				shadow_offset)) return std::nullopt;
		result.push_back({operation.guest_pc, shadow_offset, operation.opcode,
			operation.changes_location, operation.encoding});
		previous_pc = operation.guest_pc;
	}
	return result;
}

// Re-encode every source-PC location change as DW_CFA_set_loc against the
// translated shadow address. Non-location CFI operations retain their exact
// operands and ordering. The returned program is suitable for a synthetic
// FDE whose initial_location is shadow_base; registration/lifetime remain the
// caller's responsibility.
inline std::optional<std::vector<char>> RewriteEhFrameCfiForShadow(
		std::span<const char> instructions, std::uint64_t guest_function_begin,
		std::uint64_t guest_function_end, std::uint64_t code_alignment,
		std::span<const EhFrameShadowPcMapping> mappings,
		std::uint64_t shadow_base) {
	const auto operations = DecodeEhFrameCfiOperations(instructions,
		guest_function_begin, guest_function_end, code_alignment);
	if (!operations) return std::nullopt;
	const auto mapped = MapEhFrameCfiToShadow(*operations,
		guest_function_begin, mappings);
	if (!mapped) return std::nullopt;
	std::vector<char> result;
	for (const auto& operation : *mapped) {
		if (!operation.changes_location) {
			result.insert(result.end(), operation.encoding.begin(),
				operation.encoding.end());
			continue;
		}
		if (operation.shadow_offset > UINT64_MAX - shadow_base)
			return std::nullopt;
		const auto shadow_pc = shadow_base + operation.shadow_offset;
		result.push_back(static_cast<char>(0x01)); // DW_CFA_set_loc
		for (unsigned index = 0; index < 8; ++index)
			result.push_back(static_cast<char>(shadow_pc >> (index * 8)));
	}
	return result;
}

inline void AppendUleb(std::vector<char>& bytes, std::uint64_t value) {
	while (value >= 0x80) {
		bytes.push_back(static_cast<char>((value & 0x7f) | 0x80));
		value >>= 7;
	}
	bytes.push_back(static_cast<char>(value));
}

inline void AppendSleb(std::vector<char>& bytes, std::int64_t value) {
	bool more = true;
	while (more) {
		auto byte = static_cast<std::uint8_t>(value & 0x7f);
		value >>= 7;
		const bool sign = (byte & 0x40) != 0;
		more = !((value == 0 && !sign) || (value == -1 && sign));
		if (more) byte |= 0x80;
		bytes.push_back(static_cast<char>(byte));
	}
}

inline void AppendU64(std::vector<char>& bytes, std::uint64_t value) {
	for (unsigned index = 0; index < 8; ++index)
		bytes.push_back(static_cast<char>(value >> (index * 8)));
}

// Build an owned, self-contained .eh_frame record for a translated function.
// The deliberately narrow profile uses absolute 64-bit FDE addresses and
// refuses personality, LSDA, signal-frame, and legacy augmentation until
// those records can be preserved without changing exception semantics.
inline std::optional<std::vector<char>> BuildShadowEhFrame(
		const EhFrameCfiProgram& program,
		std::span<const EhFrameShadowPcMapping> mappings,
		std::uint64_t shadow_base, std::uint64_t shadow_size) {
	if (program.function_begin >= program.function_end || !program.code_alignment ||
		!shadow_base || !shadow_size || shadow_base > UINT64_MAX - shadow_size ||
		program.has_personality_augmentation || program.has_lsda_encoding ||
		program.has_fde_augmentation || program.has_signal_frame ||
		program.has_legacy_eh_augmentation) return std::nullopt;
	std::size_t mapped_function_end = 0;
	if (program.function_end - program.function_begin > SIZE_MAX ||
		!cfi_detail::MapGuestOffsetToShadow(mappings,
			static_cast<std::size_t>(program.function_end - program.function_begin),
			mapped_function_end) || mapped_function_end != shadow_size)
		return std::nullopt;
	const auto rewritten = RewriteEhFrameCfiForShadow(program.FdeBytes(),
		program.function_begin, program.function_end, program.code_alignment,
		mappings, shadow_base);
	if (!rewritten) return std::nullopt;

	std::vector<char> cie;
	const auto cie_bytes = program.CieBytes();
	// CIE rules are shared by all FDEs, so a location change has no
	// function-relative PC map. Never copy such a rule into the shadow.
	if (!cfi_detail::VisitOperations(cie_bytes, 0, 0, program.code_alignment,
			[](auto, auto, bool changes_location, auto) {
				return !changes_location;
			})) return std::nullopt;
	cie.reserve(cie_bytes.size() + 32);
	cie.push_back('\3'); // CIE version 3: ULEB128 return-register encoding.
	cie.insert(cie.end(), {'z', 'R', '\0'});
	AppendUleb(cie, program.code_alignment);
	AppendSleb(cie, program.data_alignment);
	AppendUleb(cie, program.return_register);
	AppendUleb(cie, 1); // augmentation data length
	cie.push_back('\0'); // DW_EH_PE_absptr
	cie.insert(cie.end(), cie_bytes.begin(), cie_bytes.end());
	if (cie.size() > UINT32_MAX - 4) return std::nullopt;

	std::vector<char> result;
	result.reserve(cie.size() + rewritten->size() + 48);
	const auto cie_record_start = result.size();
	result.insert(result.end(), 4, '\0'); // CIE length placeholder
	result.insert(result.end(), 4, '\0'); // CIE identifier
	result.insert(result.end(), cie.begin(), cie.end());
	const auto cie_length = result.size() - cie_record_start - 4;
	if (cie_length > UINT32_MAX) return std::nullopt;
	for (unsigned index = 0; index < 4; ++index)
		result[cie_record_start + index] = static_cast<char>(cie_length >> (index * 8));

	const auto fde_record_start = result.size();
	result.insert(result.end(), 4, '\0'); // FDE length
	const auto cie_pointer_field = result.size();
	if (cie_pointer_field < cie_record_start ||
		cie_pointer_field - cie_record_start > UINT32_MAX) return std::nullopt;
	const auto cie_delta = cie_pointer_field - cie_record_start;
	for (unsigned index = 0; index < 4; ++index)
		result.push_back(static_cast<char>(cie_delta >> (index * 8)));
	AppendU64(result, shadow_base);
	AppendU64(result, shadow_size);
	AppendUleb(result, 0); // no FDE augmentation
	result.insert(result.end(), rewritten->begin(), rewritten->end());
	const auto fde_length = result.size() - fde_record_start - 4;
	if (fde_length > UINT32_MAX) return std::nullopt;
	for (unsigned index = 0; index < 4; ++index)
		result[fde_record_start + index] = static_cast<char>(fde_length >> (index * 8));
	result.insert(result.end(), 4, '\0'); // .eh_frame terminator
	return result;
}

inline std::vector<EhFrameCfiProgram> ReadEhFrameCfiProgramsFromProgramHeaders(
		std::span<const char> elf) {
	using namespace unwind_detail;
	if (elf.size() < 64 || std::memcmp(elf.data(), "\x7f" "ELF", 4) != 0 ||
		static_cast<unsigned char>(elf[4]) != 2 ||
		static_cast<unsigned char>(elf[5]) != 1) return {};
	std::size_t type_offset = 16;
	std::size_t machine_offset = 18;
	const auto elf_type = ReadUnsigned(elf, type_offset, 2);
	const auto machine = ReadUnsigned(elf, machine_offset, 2);
	if (!elf_type || (*elf_type != 2 && *elf_type != 3) ||
		!machine || *machine != 62) return {};
	std::size_t cursor = 32;
	const auto program_offset = ReadUnsigned(elf, cursor, 8);
	cursor = 54;
	const auto entry_size = ReadUnsigned(elf, cursor, 2);
	const auto entry_count = ReadUnsigned(elf, cursor, 2);
	if (!program_offset || !entry_size || !entry_count || *entry_size != 56 ||
		!*entry_count || *entry_count == 0xffff || *program_offset > elf.size() ||
		*entry_count > (elf.size() - *program_offset) / *entry_size) return {};

	struct Load final {
		std::uint64_t file_offset;
		std::uint64_t virtual_address;
		std::uint64_t file_size;
		std::uint64_t memory_size;
		std::uint32_t flags;
	};
	std::vector<Load> loads;
	std::optional<Load> unwind_header;
	for (std::uint64_t index = 0; index < *entry_count; ++index) {
		std::size_t field = static_cast<std::size_t>(
			*program_offset + index * *entry_size);
		const auto type = ReadUnsigned(elf, field, 4);
		const auto flags = ReadUnsigned(elf, field, 4);
		const auto file_offset = ReadUnsigned(elf, field, 8);
		const auto virtual_address = ReadUnsigned(elf, field, 8);
		field += 8;
		const auto file_size = ReadUnsigned(elf, field, 8);
		const auto memory_size = ReadUnsigned(elf, field, 8);
		if (!type || !flags || !file_offset || !virtual_address ||
			!file_size || !memory_size || *file_offset > elf.size() ||
			*file_size > elf.size() - *file_offset ||
			*virtual_address > UINT64_MAX - *memory_size || *file_size > *memory_size)
			return {};
		const Load load{*file_offset, *virtual_address, *file_size,
			*memory_size, static_cast<std::uint32_t>(*flags)};
		if (*type == 1) loads.push_back(load);
		else if (*type == 0x6474e550) {
			if (unwind_header) return {};
			unwind_header = load;
		}
	}
	if (!unwind_header || unwind_header->file_size < 8) return {};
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
			*eh_frame_address - load.virtual_address >= load.file_size) continue;
		const auto relative = *eh_frame_address - load.virtual_address;
		const auto file_offset = load.file_offset + relative;
		const auto remaining = load.file_size - relative;
		return ReadEhFrameCfiPrograms(elf.subspan(static_cast<std::size_t>(file_offset),
			static_cast<std::size_t>(remaining)), *eh_frame_address, executable_ranges);
	}
	return {};
}

} // namespace winand::elf::detail
