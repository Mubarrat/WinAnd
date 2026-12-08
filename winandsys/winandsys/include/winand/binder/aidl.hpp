#pragma once

#include "winand/binder/fixed_string.hpp"
#include "winand/binder/commands.hpp"
#include "winand/binder/parcel.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace winand::ipc::binder {

inline constexpr uint32_t interface_transaction = kernel::FourCC<'_', 'N', 'T', 'F'>();
inline constexpr uint32_t ping_transaction = kernel::FourCC<'_', 'P', 'N', 'G'>();

static_assert(interface_transaction == UINT32_C(0x5f4e5446));
static_assert(ping_transaction == UINT32_C(0x5f504e47));

template <FixedString Descriptor, uint32_t Code, typename Reply, typename... Args>
struct AidlMethod {
    static constexpr auto descriptor = Descriptor;
    static constexpr uint32_t code = Code;
    using return_type = Reply;
    using args_type = std::tuple<Args...>;
};

template <FixedString Descriptor, uint32_t Code, typename... Args>
struct AidlOnewayMethod : AidlMethod<Descriptor, Code, void, Args...> {
    static constexpr bool one_way = true;
};

template <typename... Methods>
consteval bool UniqueCodes() {
    constexpr std::array<uint32_t, sizeof...(Methods)> codes{Methods::code...};
    for (size_t left = 0; left < codes.size(); ++left) {
        for (size_t right = left + 1; right < codes.size(); ++right) {
            if (codes[left] == codes[right]) return false;
        }
    }
    return true;
}

template <FixedString Descriptor, typename... Methods>
struct AidlInterface {
    static_assert(UniqueCodes<Methods...>(), "AIDL transaction codes must be unique");
    static_assert(((Methods::descriptor.view() == Descriptor.view()) && ...),
                  "AIDL method descriptor does not match its interface");

    static constexpr auto descriptor = Descriptor;
    using methods = std::tuple<Methods...>;

    static constexpr bool Contains(uint32_t code) noexcept {
        return ((Methods::code == code) || ...);
    }
};

template <FixedString Name, auto Value>
struct ServiceEntry {
    static constexpr auto name = Name;
    static constexpr auto value = Value;
};

template <typename... Entries>
class ServiceMap final {
    static constexpr size_t size_ = sizeof...(Entries);
    using Value = std::common_type_t<decltype(Entries::value)...>;
    using EntryArray = std::array<std::pair<std::string_view, Value>, size_>;

    static consteval EntryArray MakeEntries() {
        EntryArray entries{{std::pair{Entries::name.view(), Entries::value}...}};
        std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
            return left.first < right.first;
        });
        for (size_t index = 1; index < entries.size(); ++index) {
            if (entries[index - 1].first == entries[index].first)
                throw "duplicate built-in Binder service name";
        }
        return entries;
    }

public:
    static constexpr auto entries = MakeEntries();

    static constexpr std::optional<Value> Find(std::string_view name) noexcept {
        const auto found = std::lower_bound(entries.begin(), entries.end(), name,
            [](const auto& entry, std::string_view key) { return entry.first < key; });
        if (found == entries.end() || found->first != name) return std::nullopt;
        return found->second;
    }

    static constexpr std::optional<Value> Find(std::u16string_view name) noexcept {
        const auto less = [](std::string_view left, std::u16string_view right) {
            const size_t common = std::min(left.size(), right.size());
            for (size_t index = 0; index < common; ++index) {
                const auto lhs = static_cast<unsigned char>(left[index]);
                const char16_t rhs = right[index];
                if (lhs < rhs) return true;
                if (lhs > rhs) return false;
            }
            return left.size() < right.size();
        };
        size_t first = 0;
        size_t last = entries.size();
        while (first < last) {
            const size_t middle = first + (last - first) / 2;
            if (less(entries[middle].first, name)) first = middle + 1;
            else last = middle;
        }
        if (first == entries.size()) return std::nullopt;
        const auto key = entries[first].first;
        if (key.size() != name.size()) return std::nullopt;
        for (size_t index = 0; index < key.size(); ++index) {
            if (static_cast<unsigned char>(key[index]) != name[index]) return std::nullopt;
        }
        return entries[first].second;
    }
};

} // namespace winand::ipc::binder
