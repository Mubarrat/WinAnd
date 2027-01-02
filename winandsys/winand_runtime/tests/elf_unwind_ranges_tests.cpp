#include "elf_unwind_ranges.h"
#include "elf_unwind_cfi.h"
#include "elf_plt_ranges.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <source_location>
#include <iostream>
#include <span>
#include <vector>

namespace {

void Require(bool value, std::source_location location = std::source_location::current()) {
	if (!value) {
		std::fprintf(stderr, "Requirement failed at %s:%u\n",
			location.file_name(), location.line());
		std::abort();
	}
}

void Append32(std::vector<char>& bytes, std::uint32_t value) {
	for (unsigned index = 0; index < 4; ++index)
		bytes.push_back(static_cast<char>(value >> (index * 8)));
}

std::vector<char> MakeEhFrame(std::uint8_t fde_encoding = 0x1b,
                             std::uint64_t section_address = 0x1000) {
	std::vector<char> bytes;
	// CIE: version 1, zR augmentation, code alignment 1, data alignment -8,
	// return register 16, and a PC-relative signed-32 FDE pointer encoding.
	Append32(bytes, 13);
	Append32(bytes, 0);
	bytes.insert(bytes.end(), {'\x01', 'z', 'R', '\0', '\x01', '\x78', '\x10',
		'\x01', static_cast<char>(fde_encoding)});

	// FDE: CIE pointer is a backward offset from its own field (offset 21).
	// The initial location is 0x2000, encoded relative to the field at 0x1019.
	Append32(bytes, 13);
	Append32(bytes, 21);
	Append32(bytes, static_cast<std::uint32_t>(
		0x2000 - (section_address + 25)));
	Append32(bytes, 0x30);
	bytes.push_back('\0'); // Empty FDE augmentation payload.
	Append32(bytes, 0); // Terminator.
	return bytes;
}

void FindsPcRelativeFdeRanges() {
	const auto eh_frame = MakeEhFrame();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2030}};
	const auto ranges = winand::elf::detail::ReadEhFrameFunctionRanges(
		eh_frame, 0x1000, executable);
	Require(ranges.size() == 1);
	Require(ranges.front().first == 0x2000);
	Require(ranges.front().second == 0x2030);
}

void RejectsRangesOutsideExecutableSections() {
	const auto eh_frame = MakeEhFrame();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x202f}};
	const auto ranges = winand::elf::detail::ReadEhFrameFunctionRanges(
		eh_frame, 0x1000, executable);
	Require(ranges.empty());
}

void RejectsIndirectFdeEncodings() {
	const auto eh_frame = MakeEhFrame(0x9b);
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2030}};
	const auto ranges = winand::elf::detail::ReadEhFrameFunctionRanges(
		eh_frame, 0x1000, executable);
	Require(ranges.empty());
}

void Write16(std::vector<char>& bytes, std::size_t offset, std::uint16_t value) {
	for (unsigned index = 0; index < 2; ++index)
		bytes[offset + index] = static_cast<char>(value >> (index * 8));
}

void Write32(std::vector<char>& bytes, std::size_t offset, std::uint32_t value) {
	for (unsigned index = 0; index < 4; ++index)
		bytes[offset + index] = static_cast<char>(value >> (index * 8));
}

void Write64(std::vector<char>& bytes, std::size_t offset, std::uint64_t value) {
	for (unsigned index = 0; index < 8; ++index)
		bytes[offset + index] = static_cast<char>(value >> (index * 8));
}

std::vector<char> MakeManyFdes(std::size_t count) {
	std::vector<char> bytes;
	Append32(bytes, 13);
	Append32(bytes, 0);
	bytes.insert(bytes.end(), {'\x01', 'z', 'R', '\0', '\x01', '\x78', '\x10',
		'\x01', static_cast<char>(0x1b)});
	for (std::size_t index = 0; index < count; ++index) {
		const auto record_start = bytes.size();
		Append32(bytes, 14);
		Append32(bytes, static_cast<std::uint32_t>(record_start + 4));
		const auto function_begin = std::uint64_t{0x2000} + index * 16;
		const auto location_field = std::uint64_t{0x1000} + record_start + 8;
		Append32(bytes, static_cast<std::uint32_t>(
			static_cast<std::int32_t>(static_cast<std::int64_t>(function_begin) -
				static_cast<std::int64_t>(location_field))));
		Append32(bytes, 16);
		bytes.push_back('\0');
		bytes.push_back(static_cast<char>(0x4f)); // advance_loc 15
	}
	Append32(bytes, 0);
	return bytes;
}

void WriteProgramHeader(std::vector<char>& elf, std::size_t index,
		std::uint32_t type, std::uint32_t flags,
		std::uint64_t file_offset, std::uint64_t virtual_address,
		std::uint64_t file_size, std::uint64_t memory_size) {
	const auto offset = 64 + index * 56;
	Write32(elf, offset, type);
	Write32(elf, offset + 4, flags);
	Write64(elf, offset + 8, file_offset);
	Write64(elf, offset + 16, virtual_address);
	Write64(elf, offset + 24, 0);
	Write64(elf, offset + 32, file_size);
	Write64(elf, offset + 40, memory_size);
	Write64(elf, offset + 48, 0x1000);
}

void FindsEhFrameWithoutSectionHeaders() {
	constexpr std::size_t eh_frame_file_offset = 0x300;
	constexpr std::uint64_t eh_frame_address = 0x1300;
	constexpr std::size_t header_file_offset = 0x200;
	constexpr std::uint64_t header_address = 0x1200;
	constexpr std::size_t code_file_offset = 0x1000;
	constexpr std::uint64_t code_address = 0x2000;
	const auto eh_frame = MakeEhFrame(0x1b, eh_frame_address);
	std::vector<char> elf(code_file_offset + 0x30);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 3);
	WriteProgramHeader(elf, 0, 1, 5, code_file_offset, code_address, 0x30, 0x30);
	WriteProgramHeader(elf, 1, 1, 4, eh_frame_file_offset, eh_frame_address,
		eh_frame.size(), eh_frame.size());
	WriteProgramHeader(elf, 2, 0x6474e550, 4, header_file_offset,
		header_address, 12, 12);
	// version=1, pcrel/sdata4 .eh_frame pointer, udata4 FDE count,
	// datarel/sdata4 search-table encoding.
	elf[header_file_offset] = 1;
	elf[header_file_offset + 1] = static_cast<char>(0x1b);
	elf[header_file_offset + 2] = 0x03;
	elf[header_file_offset + 3] = static_cast<char>(0x3b);
	Write32(elf, header_file_offset + 4,
		static_cast<std::uint32_t>(eh_frame_address - (header_address + 4)));
	Write32(elf, header_file_offset + 8, 1);
	std::copy(eh_frame.begin(), eh_frame.end(),
		elf.begin() + eh_frame_file_offset);

	const auto ranges = winand::elf::detail::ReadEhFrameFunctionRangesFromProgramHeaders(elf);
	Require(ranges.size() == 1);
	Require(ranges.front().first == code_address);
	Require(ranges.front().second == code_address + 0x30);
}


void FindsPltEntriesWithoutSectionHeaders() {
	constexpr std::size_t dynamic_offset = 0x200;
	constexpr std::uint64_t dynamic_address = 0x1200;
	constexpr std::size_t relocation_offset = 0x280;
	constexpr std::uint64_t relocation_address = 0x1280;
	constexpr std::size_t code_offset = 0x1000;
	constexpr std::uint64_t code_address = 0x2000;
	constexpr std::uint64_t got_address = 0x3000;
	std::vector<char> elf(code_offset + 0x100);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 4);
	WriteProgramHeader(elf, 0, 1, 5, code_offset, code_address, 0x100, 0x100);
	WriteProgramHeader(elf, 1, 1, 4, dynamic_offset, dynamic_address, 0x100, 0x100);
	WriteProgramHeader(elf, 2, 2, 4, dynamic_offset, dynamic_address, 64, 64);
	WriteProgramHeader(elf, 3, 1, 6, 0x400, got_address, 0x100, 0x100);

	// DT_JMPREL, DT_PLTRELSZ, DT_PLTREL=DT_RELA, DT_NULL.
	Write64(elf, dynamic_offset, 23);
	Write64(elf, dynamic_offset + 8, relocation_address);
	Write64(elf, dynamic_offset + 16, 2);
	Write64(elf, dynamic_offset + 24, 24);
	Write64(elf, dynamic_offset + 32, 20);
	Write64(elf, dynamic_offset + 40, 7);
	Write64(elf, dynamic_offset + 48, 0);
	Write64(elf, dynamic_offset + 56, 0);

	// One R_X86_64_JUMP_SLOT relocation points at the GOT slot used by PLT0.
	Write64(elf, relocation_offset, got_address);
	Write64(elf, relocation_offset + 8, (std::uint64_t{1} << 32) | 7);
	Write64(elf, relocation_offset + 16, 0);

	// Classic 16-byte PLT entry: jmp *GOT(%rip); push relocation-index; jmp PLT0.
	elf[code_offset] = static_cast<char>(0xff);
	elf[code_offset + 1] = static_cast<char>(0x25);
	const auto displacement = static_cast<std::int32_t>(
		got_address - (code_address + 6));
	std::memcpy(elf.data() + code_offset + 2, &displacement, sizeof(displacement));
	elf[code_offset + 6] = 0x68;
	Write32(elf, code_offset + 7, 0);
	elf[code_offset + 11] = static_cast<char>(0xe9);
	Write32(elf, code_offset + 12, 0);

	const auto ranges = winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(elf);
	Require(ranges.size() == 1);
	Require(ranges.front().first == code_address);
	Require(ranges.front().second == code_address + 16);

	// A RIP-relative indirect jump that misses the verified GOT slot is not
	// admitted as a PLT entry.
	const auto unrelated_displacement = static_cast<std::int32_t>(displacement + 1);
	std::memcpy(elf.data() + code_offset + 2, &unrelated_displacement,
		sizeof(unrelated_displacement));
	Require(winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(elf).empty());
}


void FindsEndbrBndPltEntries() {
	constexpr std::size_t dynamic_offset = 0x200;
	constexpr std::uint64_t dynamic_address = 0x1200;
	constexpr std::size_t relocation_offset = 0x280;
	constexpr std::uint64_t relocation_address = 0x1280;
	constexpr std::size_t code_offset = 0x1000;
	constexpr std::uint64_t code_address = 0x2000;
	constexpr std::uint64_t got_address = 0x3000;
	std::vector<char> elf(code_offset + 0x100);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 4);
	WriteProgramHeader(elf, 0, 1, 5, code_offset, code_address, 0x100, 0x100);
	WriteProgramHeader(elf, 1, 1, 4, dynamic_offset, dynamic_address, 0x100, 0x100);
	WriteProgramHeader(elf, 2, 2, 4, dynamic_offset, dynamic_address, 64, 64);
	WriteProgramHeader(elf, 3, 1, 6, 0x400, got_address, 0x100, 0x100);
	Write64(elf, dynamic_offset, 23);
	Write64(elf, dynamic_offset + 8, relocation_address);
	Write64(elf, dynamic_offset + 16, 2);
	Write64(elf, dynamic_offset + 24, 24);
	Write64(elf, dynamic_offset + 32, 20);
	Write64(elf, dynamic_offset + 40, 7);
	Write64(elf, dynamic_offset + 48, 0);
	Write64(elf, dynamic_offset + 56, 0);
	Write64(elf, relocation_offset, got_address);
	Write64(elf, relocation_offset + 8, (std::uint64_t{1} << 32) | 7);
	Write64(elf, relocation_offset + 16, 0);

	// CET PLT entry: ENDBR64; BND JMPQ *GOT(%rip).
	elf[code_offset] = static_cast<char>(0xf3);
	elf[code_offset + 1] = 0x0f;
	elf[code_offset + 2] = 0x1e;
	elf[code_offset + 3] = static_cast<char>(0xfa);
	elf[code_offset + 4] = static_cast<char>(0xf2);
	elf[code_offset + 5] = static_cast<char>(0xff);
	elf[code_offset + 6] = 0x25;
	const auto displacement = static_cast<std::int32_t>(
		got_address - (code_address + 11));
	std::memcpy(elf.data() + code_offset + 7, &displacement, sizeof(displacement));

	const auto ranges = winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(elf);
	Require(ranges.size() == 1);
	Require(ranges.front().first == code_address);
	Require(ranges.front().second == code_address + 11);
}


void FindsPltGotEntriesWithoutSectionHeaders() {
	constexpr std::size_t dynamic_offset = 0x200;
	constexpr std::uint64_t dynamic_address = 0x1200;
	constexpr std::size_t relocation_offset = 0x280;
	constexpr std::uint64_t relocation_address = 0x1280;
	constexpr std::size_t code_offset = 0x1000;
	constexpr std::uint64_t code_address = 0x2000;
	constexpr std::uint64_t got_address = 0x3000;
	std::vector<char> elf(code_offset + 0x100);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 4);
	WriteProgramHeader(elf, 0, 1, 5, code_offset, code_address, 0x100, 0x100);
	WriteProgramHeader(elf, 1, 1, 4, dynamic_offset, dynamic_address, 0x100, 0x100);
	WriteProgramHeader(elf, 2, 2, 4, dynamic_offset, dynamic_address, 64, 64);
	WriteProgramHeader(elf, 3, 1, 6, 0x400, got_address, 0x100, 0x100);

	// A .plt.got-style entry is backed by DT_RELA / R_X86_64_GLOB_DAT,
	// rather than a DT_JMPREL / R_X86_64_JUMP_SLOT record.
	Write64(elf, dynamic_offset, 7);
	Write64(elf, dynamic_offset + 8, relocation_address);
	Write64(elf, dynamic_offset + 16, 8);
	Write64(elf, dynamic_offset + 24, 24);
	Write64(elf, dynamic_offset + 32, 9);
	Write64(elf, dynamic_offset + 40, 24);
	Write64(elf, dynamic_offset + 48, 0);
	Write64(elf, dynamic_offset + 56, 0);
	Write64(elf, relocation_offset, got_address);
	Write64(elf, relocation_offset + 8, (std::uint64_t{1} << 32) | 6);
	Write64(elf, relocation_offset + 16, 0);

	elf[code_offset] = static_cast<char>(0xff);
	elf[code_offset + 1] = static_cast<char>(0x25);
	const auto displacement = static_cast<std::int32_t>(
		got_address - (code_address + 6));
	std::memcpy(elf.data() + code_offset + 2, &displacement, sizeof(displacement));

	const auto ranges = winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(elf);
	Require(ranges.size() == 1);
	Require(ranges.front().first == code_address);
	Require(ranges.front().second == code_address + 6);
}

void RejectsMalformedPltRelocationTables() {
	constexpr std::size_t dynamic_offset = 0x200;
	constexpr std::uint64_t dynamic_address = 0x1200;
	std::vector<char> elf(0x1100);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 3);
	WriteProgramHeader(elf, 0, 1, 5, 0x1000, 0x2000, 0x100, 0x100);
	WriteProgramHeader(elf, 1, 1, 4, dynamic_offset, dynamic_address, 0x100, 0x100);
	WriteProgramHeader(elf, 2, 2, 4, dynamic_offset, dynamic_address, 64, 64);
	Write64(elf, dynamic_offset, 23);
	Write64(elf, dynamic_offset + 8, 0x1280);
	Write64(elf, dynamic_offset + 16, 2);
	Write64(elf, dynamic_offset + 24, 25); // Not a whole RELA record.
	Write64(elf, dynamic_offset + 32, 20);
	Write64(elf, dynamic_offset + 40, 7);
	Write64(elf, dynamic_offset + 48, 0);
	Write64(elf, dynamic_offset + 56, 0);
	Require(winand::elf::detail::ReadPltFunctionRangesFromProgramHeaders(elf).empty());
}


std::vector<char> MakeEhFrameWithCfi(std::uint64_t section_address = 0x1000) {
	constexpr std::uint64_t function_address = 0x2000;
	std::vector<char> bytes;
	// CIE: zR, code alignment 1, data alignment -8, return register 16,
	// PC-relative signed-32 FDE pointers. Initial CFA is rsp+8 and RIP is
	// saved at CFA-8.
	Append32(bytes, 18);
	Append32(bytes, 0);
	bytes.insert(bytes.end(), {'\x01', 'z', 'R', '\0', '\x01', '\x78', '\x10',
		'\x01', static_cast<char>(0x1b), '\x0c', '\x07', '\x08',
		static_cast<char>(0x90), '\x01'});

	// FDE begins at byte 22. Its CIE pointer is relative to its own ID field.
	Append32(bytes, 20);
	Append32(bytes, 26);
	const auto initial_field = section_address + bytes.size();
	Append32(bytes, static_cast<std::uint32_t>(
		function_address - initial_field));
	Append32(bytes, 0x20);
	bytes.push_back('\0'); // Empty FDE augmentation.
	bytes.insert(bytes.end(), {'\x44', '\x0e', '\x10', '\x02', '\x04',
		'\x0e', '\x18'});
	Append32(bytes, 0);
	return bytes;
}

void FindsCfiProgramsWithoutSectionHeaders() {
	constexpr std::size_t header_offset = 0x200;
	constexpr std::uint64_t header_address = 0x1200;
	constexpr std::size_t eh_frame_offset = 0x300;
	constexpr std::uint64_t eh_frame_address = 0x1300;
	constexpr std::size_t code_offset = 0x1000;
	constexpr std::uint64_t code_address = 0x2000;
	const auto eh_frame = MakeEhFrameWithCfi(eh_frame_address);
	std::vector<char> elf(code_offset + 0x100);
	elf[0] = '\x7f';
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	Write16(elf, 16, 3);
	Write16(elf, 18, 62);
	Write32(elf, 20, 1);
	Write64(elf, 32, 64);
	Write16(elf, 54, 56);
	Write16(elf, 56, 3);
	WriteProgramHeader(elf, 0, 1, 5, code_offset, code_address, 0x100, 0x100);
	WriteProgramHeader(elf, 1, 1, 4, eh_frame_offset, eh_frame_address,
		0x100, 0x100);
	WriteProgramHeader(elf, 2, 0x6474e550, 4, header_offset,
		header_address, 12, 12);
	elf[header_offset] = 1;
	elf[header_offset + 1] = static_cast<char>(0x1b);
	elf[header_offset + 2] = 0x03;
	elf[header_offset + 3] = static_cast<char>(0x3b);
	Write32(elf, header_offset + 4, static_cast<std::uint32_t>(
		eh_frame_address - (header_address + 4)));
	Write32(elf, header_offset + 8, 1);
	std::copy(eh_frame.begin(), eh_frame.end(), elf.begin() + eh_frame_offset);

	const auto programs = winand::elf::detail::ReadEhFrameCfiProgramsFromProgramHeaders(elf);
	Require(programs.size() == 1);
	Require(programs.front().function_begin == code_address);
	Require(programs.front().function_end == code_address + 0x20);
	Require(!programs.front().fde_instructions.empty());
}

void ReadsCfiProgramsAndMapsLocationChangesToExpandedShadowPcs() {
	const auto eh_frame = MakeEhFrameWithCfi();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2020}};
	const auto programs = winand::elf::detail::ReadEhFrameCfiPrograms(
		eh_frame, 0x1000, executable);
	Require(programs.size() == 1);
	const auto& program = programs.front();
	Require(program.function_begin == 0x2000);
	Require(program.function_end == 0x2020);
	Require(program.code_alignment == 1);
	Require(program.data_alignment == -8);
	Require(program.return_register == 16);
	Require(!program.cie_instructions.empty());
	Require(!program.fde_instructions.empty());

	const auto operations = winand::elf::detail::DecodeEhFrameCfiOperations(
		program.fde_instructions, program.function_begin, program.function_end,
		program.code_alignment);
	Require(operations.has_value());
	Require(operations->size() == 4);
	Require((*operations)[0].changes_location);
	Require((*operations)[0].guest_pc == 0x2004);
	Require((*operations)[1].guest_pc == 0x2004);
	Require((*operations)[2].changes_location);
	Require((*operations)[2].guest_pc == 0x2008);
	Require((*operations)[3].guest_pc == 0x2008);

	const std::array mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 4, 0, 4, true, false},
		winand::elf::detail::EhFrameShadowPcMapping{4, 6, 4, 1, false, false},
		winand::elf::detail::EhFrameShadowPcMapping{10, 27, 5, 27, true, false}};
	const auto mapped = winand::elf::detail::MapEhFrameCfiToShadow(
		*operations, program.function_begin, mappings);
	Require(mapped.has_value());
	Require(mapped->size() == operations->size());
	Require((*mapped)[0].shadow_offset == 4);
	Require((*mapped)[1].shadow_offset == 4);
	Require((*mapped)[2].shadow_offset == 13);
	Require((*mapped)[3].shadow_offset == 13);

	const auto rewritten = winand::elf::detail::RewriteEhFrameCfiForShadow(
		program.fde_instructions, program.function_begin, program.function_end,
		program.code_alignment, mappings, 0x7000);
	Require(rewritten.has_value());
	const auto shadow_operations = winand::elf::detail::DecodeEhFrameCfiOperations(
		*rewritten, 0x7000, 0x7025, program.code_alignment);
	Require(shadow_operations.has_value());
	Require(shadow_operations->size() == 4);
	Require((*shadow_operations)[0].guest_pc == 0x7004);
	Require((*shadow_operations)[1].guest_pc == 0x7004);
	Require((*shadow_operations)[2].guest_pc == 0x700d);
	Require((*shadow_operations)[3].guest_pc == 0x700d);
	Require(!winand::elf::detail::RewriteEhFrameCfiForShadow(
		program.fde_instructions, program.function_begin, program.function_end,
		program.code_alignment, mappings, UINT64_MAX - 4));

	const std::array continuation_mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 4, 0, 4, true, false},
		winand::elf::detail::EhFrameShadowPcMapping{4, 5, 4, 0, false, true}};
	const std::array continuation_operation{
		winand::elf::detail::EhFrameCfiOperation{0x2004, 0x00, false, {'\0'}}};
	const auto continuation = winand::elf::detail::MapEhFrameCfiToShadow(
		continuation_operation, program.function_begin, continuation_mappings);
	Require(continuation.has_value());
	Require(continuation->front().shadow_offset == 4);
}

void DecodesScaledAdvancesAndSetLocation() {
	const std::array<char, 3> advance{
		static_cast<char>(0x42), static_cast<char>(0x02), static_cast<char>(0x03)};
	const auto scaled = winand::elf::detail::DecodeEhFrameCfiOperations(
		advance, 0x2000, 0x2020, 2);
	Require(scaled.has_value());
	Require(scaled->size() == 2);
	Require((*scaled)[0].guest_pc == 0x2004);
	Require((*scaled)[1].guest_pc == 0x200a);

	std::array<char, 9> set_location{};
	set_location[0] = 0x01;
	const std::uint64_t target = 0x2010;
	std::memcpy(set_location.data() + 1, &target, sizeof(target));
	const auto absolute = winand::elf::detail::DecodeEhFrameCfiOperations(
		set_location, 0x2000, 0x2020, 1);
	Require(absolute.has_value());
	Require(absolute->size() == 1);
	Require(absolute->front().changes_location);
	Require(absolute->front().guest_pc == target);
}

void RejectsCfiLocationsInsideExpandedGuestInstructions() {
	const std::array operations{
		winand::elf::detail::EhFrameCfiOperation{0x2002, 0x02, true, {'\x02', '\x02'}}};
	const std::array mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 6, 0, 4, false, false},
		winand::elf::detail::EhFrameShadowPcMapping{6, 8, 4, 8, true, false}};
	Require(!winand::elf::detail::MapEhFrameCfiToShadow(
		operations, 0x2000, mappings));
}

void BuildsGenerationOwnedShadowFdeRecords() {
	const auto source = MakeEhFrameWithCfi();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2020}};
	const auto programs = winand::elf::detail::ReadEhFrameCfiPrograms(
		source, 0x1000, executable);
	Require(programs.size() == 1);
	const std::array mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 4, 0, 4, true, false},
		winand::elf::detail::EhFrameShadowPcMapping{4, 8, 4, 4, false, false},
		winand::elf::detail::EhFrameShadowPcMapping{12, 8, 8, 8, true, false},
		winand::elf::detail::EhFrameShadowPcMapping{20, 12, 16, 16, false, false}};
	constexpr std::uint64_t shadow_base = 0x700000000000;
	const auto frame = winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, shadow_base, 32);
	Require(frame.has_value());
	Require(frame->size() > 32);
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, shadow_base, 31));

	std::uint32_t cie_length = 0;
	for (unsigned index = 0; index < 4; ++index)
		cie_length |= static_cast<std::uint32_t>(
			static_cast<unsigned char>((*frame)[index])) << (index * 8);
	const auto fde_offset = static_cast<std::size_t>(4 + cie_length);
	Require(fde_offset + 8 < frame->size());
	const std::array shadow_executable{
		winand::elf::detail::ElfExecutableRange{shadow_base, shadow_base + 32}};
	const auto rewritten = winand::elf::detail::ReadEhFrameCfiPrograms(
		std::span<const char>(*frame).first(frame->size() - 4), 0,
		shadow_executable);
	Require(rewritten.size() == 1);
	Require(rewritten.front().function_begin == shadow_base);
	Require(rewritten.front().function_end == shadow_base + 32);
	const auto operations = winand::elf::detail::DecodeEhFrameCfiOperations(
		rewritten.front().fde_instructions, shadow_base, shadow_base + 32,
		rewritten.front().code_alignment);
	Require(operations.has_value());
	Require(std::ranges::any_of(*operations, [&](const auto& operation) {
		return operation.changes_location && operation.guest_pc == shadow_base + 4;
	}));
	Require(std::ranges::any_of(*operations, [&](const auto& operation) {
		return operation.changes_location && operation.guest_pc == shadow_base + 12;
	}));
}

void BuildsShadowFdesWithCieOnlyRules() {
	const auto source = MakeEhFrameWithCfi();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2020}};
	auto programs = winand::elf::detail::ReadEhFrameCfiPrograms(
		source, 0x1000, executable);
	Require(programs.size() == 1);
	programs.front().fde_instructions.clear();
	const std::array mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 32, 0, 32, true, false}};
	constexpr std::uint64_t shadow_base = 0x700000000000;
	const auto frame = winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, shadow_base, 32);
	Require(frame.has_value());
	const auto rewritten = winand::elf::detail::ReadEhFrameCfiPrograms(
		std::span<const char>(*frame).first(frame->size() - 4), 0,
		std::array{winand::elf::detail::ElfExecutableRange{
			shadow_base, shadow_base + 32}});
	Require(rewritten.size() == 1);
	Require(rewritten.front().fde_instructions.empty());

	// A CIE producer must not smuggle an absolute PC into a shadow record.
	std::array<char, 9> cie_set_location{0x01};
	programs.front().mapped_cie = cie_set_location;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, shadow_base, 32));
}

void RefusesShadowFdesThatWouldDropExceptionSemantics() {
	const auto source = MakeEhFrameWithCfi();
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2020}};
	auto programs = winand::elf::detail::ReadEhFrameCfiPrograms(
		source, 0x1000, executable);
	Require(programs.size() == 1);
	const std::array mappings{
		winand::elf::detail::EhFrameShadowPcMapping{0, 32, 0, 32, true, false}};
	programs.front().has_personality_augmentation = true;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, 0x700000000000, 32));
	programs.front().has_personality_augmentation = false;
	programs.front().has_lsda_encoding = true;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, 0x700000000000, 32));
	programs.front().has_lsda_encoding = false;
	programs.front().has_fde_augmentation = true;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, 0x700000000000, 32));
	programs.front().has_fde_augmentation = false;
	programs.front().has_signal_frame = true;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, 0x700000000000, 32));
	programs.front().has_signal_frame = false;
	programs.front().has_legacy_eh_augmentation = true;
	Require(!winand::elf::detail::BuildShadowEhFrame(
		programs.front(), mappings, 0x700000000000, 32));
}

void RejectsAmbiguousShadowPcMaps() {
	const std::array overlapping{
		winand::elf::detail::EhFrameShadowPcMapping{0, 8, 0, 8, true, false},
		winand::elf::detail::EhFrameShadowPcMapping{8, 8, 4, 8, true, false}};
	const std::array operations{
		winand::elf::detail::EhFrameCfiOperation{0x2000, 0x00, false, {'\0'}}};
	Require(!winand::elf::detail::MapEhFrameCfiToShadow(
		operations, 0x2000, overlapping));

	const std::array inconsistent_linear{
		winand::elf::detail::EhFrameShadowPcMapping{0, 8, 0, 4, true, false}};
	Require(!winand::elf::detail::MapEhFrameCfiToShadow(
		operations, 0x2000, inconsistent_linear));
}

void RejectsMalformedCfiOpcodesAndOutOfRangeAdvances() {
	const std::array<char, 2> unknown{static_cast<char>(0x17), 0};
	Require(!winand::elf::detail::DecodeEhFrameCfiOperations(
		unknown, 0x2000, 0x2020, 1));
	const std::array<char, 2> overflow_advance{static_cast<char>(0x44), 0};
	Require(!winand::elf::detail::DecodeEhFrameCfiOperations(
		overflow_advance, 0x201e, 0x2020, 1));
}

void ParsesLargeFdeTablesWithoutAllocatingDecodedOperations() {
	constexpr std::size_t fde_count = 25000;
	const auto eh_frame = MakeManyFdes(fde_count);
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{
			0x2000, 0x2000 + fde_count * 16}};
	const auto programs = winand::elf::detail::ReadEhFrameCfiPrograms(
		eh_frame, 0x1000, executable);
	Require(programs.size() == fde_count);
	Require(programs.front().function_begin == 0x2000);
	Require(programs.back().function_begin == 0x2000 + (fde_count - 1) * 16);
	for (const auto& program : programs) {
		Require(program.fde_instructions.size() == 1);
		Require(winand::elf::detail::cfi_detail::ValidateOperations(
			program.fde_instructions, program.function_begin,
			program.function_end, program.code_alignment));
	}
}

void IgnoresTruncatedRecords() {
	auto eh_frame = MakeEhFrame();
	eh_frame.resize(30);
	const std::array executable{
		winand::elf::detail::ElfExecutableRange{0x2000, 0x2030}};
	const auto ranges = winand::elf::detail::ReadEhFrameFunctionRanges(
		eh_frame, 0x1000, executable);
	Require(ranges.empty());
}

} // namespace

int main() {
	FindsPcRelativeFdeRanges();
	RejectsRangesOutsideExecutableSections();
	RejectsIndirectFdeEncodings();
	FindsEhFrameWithoutSectionHeaders();
	FindsPltEntriesWithoutSectionHeaders();
	FindsEndbrBndPltEntries();
	FindsPltGotEntriesWithoutSectionHeaders();
	RejectsMalformedPltRelocationTables();
	IgnoresTruncatedRecords();
	ReadsCfiProgramsAndMapsLocationChangesToExpandedShadowPcs();
	BuildsGenerationOwnedShadowFdeRecords();
	BuildsShadowFdesWithCieOnlyRules();
	RefusesShadowFdesThatWouldDropExceptionSemantics();
	FindsCfiProgramsWithoutSectionHeaders();
	DecodesScaledAdvancesAndSetLocation();
	RejectsCfiLocationsInsideExpandedGuestInstructions();
	RejectsAmbiguousShadowPcMaps();
	RejectsMalformedCfiOpcodesAndOutOfRangeAdvances();
	ParsesLargeFdeTablesWithoutAllocatingDecodedOperations();
	std::cout << "ELF .eh_frame range and CFI mapping tests passed\n";
}
