#include "elf_unwind_ranges.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <span>
#include <vector>

namespace {

void Require(bool value) {
	if (!value) std::abort();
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
	IgnoresTruncatedRecords();
	std::cout << "ELF .eh_frame code-range tests passed\n";
}
