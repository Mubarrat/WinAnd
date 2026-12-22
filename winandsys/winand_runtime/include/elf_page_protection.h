#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <set>
#include <span>
#include <vector>

namespace winand::elf::detail {

struct ElfPageProtectionRange final {
	std::uint64_t begin = 0;
	std::uint64_t end = 0;
	std::uint32_t protection = 0;
};

struct ElfPageProtectionRun final {
	std::uint64_t begin = 0;
	std::uint64_t end = 0;
	std::uint32_t protection = 0;
};

// Resolve page protections with the same last-range-wins rule as sequential
// VirtualProtect calls, without allocating or iterating one entry per page.
// Complexity is O(R log R), where R is the number of segment ranges.
inline bool BuildElfPageProtectionRuns(
		std::uint64_t total_size, std::uint64_t page_size,
		std::span<const ElfPageProtectionRange> ranges,
		std::uint32_t default_protection,
		std::vector<ElfPageProtectionRun>& result) {
	result.clear();
	if (!page_size || (page_size & (page_size - 1)) ||
		total_size % page_size) return false;
	if (!total_size) return ranges.empty();

	struct Event final {
		std::uint64_t position;
		std::size_t range_index;
		bool entering;
	};
	std::vector<Event> events;
	if (ranges.size() > events.max_size() / 2) return false;
	events.reserve(ranges.size() * 2);
	for (std::size_t index = 0; index < ranges.size(); ++index) {
		const auto& range = ranges[index];
		if (range.begin > range.end || range.begin % page_size ||
			range.end % page_size || range.begin > total_size) return false;
		const auto end = (std::min)(range.end, total_size);
		if (range.begin == end) continue;
		events.push_back({range.begin, index, true});
		events.push_back({end, index, false});
	}
	std::ranges::sort(events, [](const Event& left, const Event& right) {
		if (left.position != right.position) return left.position < right.position;
		if (left.entering != right.entering) return !left.entering;
		return left.range_index < right.range_index;
	});

	const auto append = [&](std::uint64_t begin, std::uint64_t end,
			std::uint32_t protection) {
		if (begin == end) return;
		if (!result.empty() && result.back().end == begin &&
			result.back().protection == protection) {
			result.back().end = end;
			return;
		}
		result.push_back({begin, end, protection});
	};

	std::set<std::size_t> active;
	std::uint64_t cursor = 0;
	std::size_t event_index = 0;
	while (event_index < events.size()) {
		const auto position = events[event_index].position;
		if (position < cursor || position > total_size) return false;
		const auto protection = active.empty()
			? default_protection : ranges[*active.rbegin()].protection;
		append(cursor, position, protection);

		std::size_t group_end = event_index;
		while (group_end < events.size() &&
			events[group_end].position == position) ++group_end;
		for (auto current = event_index; current < group_end; ++current) {
			if (!events[current].entering)
				active.erase(events[current].range_index);
		}
		for (auto current = event_index; current < group_end; ++current) {
			if (events[current].entering)
				active.insert(events[current].range_index);
		}
		cursor = position;
		event_index = group_end;
	}
	const auto protection = active.empty()
		? default_protection : ranges[*active.rbegin()].protection;
	append(cursor, total_size, protection);
	return active.empty();
}

} // namespace winand::elf::detail
