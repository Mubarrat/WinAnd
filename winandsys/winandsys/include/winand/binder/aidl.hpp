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

namespace detail {

template <typename T>
struct FunctionTraits;

template <typename Return, typename... Args>
struct FunctionTraits<Return (*)(Args...)> {
    using return_type = Return;
    using args_type = std::tuple<Args...>;
};

template <typename Return, typename Class, typename... Args>
struct FunctionTraits<Return (Class::*)(Args...)> {
    using return_type = Return;
    using args_type = std::tuple<Args...>;
};

} // namespace detail

// One AIDL transaction registration: a transaction code bound to a named
// handler function. Argument and return types come from the handler
// signature. Use `oneway` for one-way methods, whose handlers return void
// and produce no reply bytes.
template <uint32_t Code, auto Handler>
struct method {
    static constexpr uint32_t code = Code;
    static constexpr auto handler = Handler;
    static constexpr bool one_way = false;
    using return_type = typename detail::FunctionTraits<decltype(Handler)>::return_type;
    using args_type = typename detail::FunctionTraits<decltype(Handler)>::args_type;
};

template <uint32_t Code, auto Handler>
struct oneway : method<Code, Handler> {
    static constexpr bool one_way = true;
};

// One raw transaction registration: a transaction code bound to a named
// handler that receives the ParcelReader positioned after the verified
// interface token and a ParcelWriter at the reply start. The handler owns
// the whole reply, including the no-exception word.
template <uint32_t Code, auto Handler>
struct raw_method {
    static constexpr uint32_t code = Code;
    static constexpr auto handler = Handler;
    static constexpr bool one_way = false;
    using return_type = typename detail::FunctionTraits<decltype(Handler)>::return_type;
    using args_type = typename detail::FunctionTraits<decltype(Handler)>::args_type;
};

// One context transaction registration: a transaction code bound to a named
// handler with the long broker signature, receiving the ParcelReader after
// the verified interface token, the reply writer, the related Binder
// handle, the caller PID, the broker context, and the reply metadata.
template <uint32_t Code, auto Handler>
struct context_method {
    static constexpr uint32_t code = Code;
    static constexpr auto handler = Handler;
    static constexpr bool one_way = false;
    using return_type = typename detail::FunctionTraits<decltype(Handler)>::return_type;
    using args_type = typename detail::FunctionTraits<decltype(Handler)>::args_type;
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
