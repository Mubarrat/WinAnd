#include "elf_page_protection.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <span>
#include <vector>

using winand::elf::detail::BuildElfPageProtectionRuns;
using winand::elf::detail::ElfPageProtectionRange;
using winand::elf::detail::ElfPageProtectionRun;

namespace {

void require(bool condition, const char* message) {
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

void require_runs(const std::vector<ElfPageProtectionRun>& actual,
		std::span<const ElfPageProtectionRun> expected, const char* message) {
	require(actual.size() == expected.size(), message);
	for (std::size_t index = 0; index < expected.size(); ++index) {
		require(actual[index].begin == expected[index].begin &&
			actual[index].end == expected[index].end &&
			actual[index].protection == expected[index].protection, message);
	}
}

void test_last_range_wins_and_gaps() {
	constexpr std::uint64_t page = 4096;
	constexpr std::uint32_t no_access = 0;
	constexpr std::uint32_t read_only = 1;
	constexpr std::uint32_t read_write = 2;
	constexpr std::uint32_t execute_read = 3;
	const ElfPageProtectionRange ranges[]{
		{page, 8 * page, read_only},
		{3 * page, 5 * page, read_write},
		{4 * page, 7 * page, execute_read},
	};
	const ElfPageProtectionRun expected[]{
		{0, page, no_access},
		{page, 3 * page, read_only},
		{3 * page, 4 * page, read_write},
		{4 * page, 7 * page, execute_read},
		{7 * page, 8 * page, read_only},
		{8 * page, 10 * page, no_access},
	};
	std::vector<ElfPageProtectionRun> actual;
	require(BuildElfPageProtectionRuns(10 * page, page, ranges,
		no_access, actual), "Valid overlapping ranges were rejected");
	require_runs(actual, expected, "Last-range-wins protection output differs");
}

void test_same_boundary_events() {
	constexpr std::uint64_t page = 4096;
	const ElfPageProtectionRange ranges[]{
		{0, 2 * page, 1},
		{2 * page, 4 * page, 2},
	};
	const ElfPageProtectionRun expected[]{
		{0, 2 * page, 1},
		{2 * page, 4 * page, 2},
	};
	std::vector<ElfPageProtectionRun> actual;
	require(BuildElfPageProtectionRuns(4 * page, page, ranges, 0, actual),
		"Adjacent ranges with a shared boundary were rejected");
	require_runs(actual, expected, "Shared-boundary events created a gap");
}

void test_large_sparse_arena_is_range_bounded() {
	constexpr std::uint64_t page = 4096;
	constexpr std::uint64_t arena_size = 19'829'882'880;
	const ElfPageProtectionRange ranges[]{
		{page, 3 * page, 1},
		{arena_size - 4 * page, arena_size - page, 3},
	};
	const ElfPageProtectionRun expected[]{
		{0, page, 0},
		{page, 3 * page, 1},
		{3 * page, arena_size - 4 * page, 0},
		{arena_size - 4 * page, arena_size - page, 3},
		{arena_size - page, arena_size, 0},
	};
	std::vector<ElfPageProtectionRun> actual;
	require(BuildElfPageProtectionRuns(arena_size, page, ranges, 0, actual),
		"Large sparse arena was rejected");
	require_runs(actual, expected,
		"Large sparse arena did not produce range-bounded output");
}

void test_invalid_ranges_fail_closed() {
	constexpr std::uint64_t page = 4096;
	std::vector<ElfPageProtectionRun> actual;
	const ElfPageProtectionRange unaligned[]{ {1, page, 1} };
	require(!BuildElfPageProtectionRuns(4 * page, page, unaligned, 0, actual),
		"Unaligned range was accepted");
	const ElfPageProtectionRange reversed[]{ {2 * page, page, 1} };
	require(!BuildElfPageProtectionRuns(4 * page, page, reversed, 0, actual),
		"Reversed range was accepted");
	require(!BuildElfPageProtectionRuns(4 * page, 0, {}, 0, actual),
		"Zero page size was accepted");
	require(!BuildElfPageProtectionRuns(4 * page, 3000, {}, 0, actual),
		"Non-power-of-two page size was accepted");
}

void test_randomized_equivalence_to_ordered_page_application() {
	constexpr std::uint64_t page = 4096;
	constexpr std::size_t page_count = 96;
	std::mt19937_64 random(0x5747554745ull);
	std::vector<ElfPageProtectionRange> ranges;
	std::vector<ElfPageProtectionRun> actual;
	for (unsigned iteration = 0; iteration < 500; ++iteration) {
		ranges.clear();
		const auto range_count = static_cast<std::size_t>(random() % 32);
		std::vector<std::uint32_t> expected(page_count, 0);
		for (std::size_t index = 0; index < range_count; ++index) {
			const auto begin = static_cast<std::size_t>(random() % (page_count + 1));
			const auto end = begin + static_cast<std::size_t>(
				random() % (page_count - begin + 1));
			const auto protection = static_cast<std::uint32_t>(random() % 4);
			ranges.push_back({begin * page, end * page, protection});
			for (auto current = begin; current < end; ++current)
				expected[current] = protection;
		}
		require(BuildElfPageProtectionRuns(page_count * page, page,
			ranges, 0, actual), "Random valid segment ranges were rejected");
		for (std::size_t current = 0; current < page_count; ++current) {
			const auto address = current * page;
			const auto found = std::find_if(actual.begin(), actual.end(),
				[address](const ElfPageProtectionRun& run) {
					return address >= run.begin && address < run.end;
				});
			require(found != actual.end() && found->protection == expected[current],
				"Boundary sweep differs from sequential last-range-wins semantics");
		}
	}
}

} // namespace

int main() {
	test_last_range_wins_and_gaps();
	test_same_boundary_events();
	test_large_sparse_arena_is_range_bounded();
	test_invalid_ranges_fail_closed();
	test_randomized_equivalence_to_ordered_page_application();
	std::cout << "ELF page-protection range tests passed\n";
}
