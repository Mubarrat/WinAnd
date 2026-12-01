#pragma once

#include <cstddef>
#include <string_view>
#include <unordered_map>
#include <optional>

namespace winand::elf {

// Build once after the backing vector is complete. Keys refer to immutable names
// owned by the image, and duplicate names preserve the first export.
class ExportIndex {
public:
    template<class Range, class Name>
    void Build(const Range& entries, Name name) {
        indices_.clear();
        indices_.reserve(entries.size());
        for (size_t index = 0; index < entries.size(); ++index)
            indices_.try_emplace(std::string_view(name(entries[index])), index);
    }
    std::optional<size_t> Find(std::string_view name) const {
        const auto entry = indices_.find(name);
        if (entry == indices_.end()) return {};
        return entry->second;
    }
private:
    std::unordered_map<std::string_view, size_t> indices_;
};

} // namespace winand::elf
