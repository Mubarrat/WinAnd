#pragma once

#include "winand/binder/parcel.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace winand::ipc::binder {

struct NullU32 {
    constexpr void WriteTo(ParcelWriter& out) const { out.WriteU32(UINT32_MAX); }
};

struct NullObj {
    constexpr void WriteTo(ParcelWriter& out) const { out.WriteU32(0); }
};

struct NullParcelable {
    constexpr void WriteTo(ParcelWriter& out) const { out.WriteU32(UINT32_MAX); }
};

template <typename T>
concept CustomSerializable = requires(const T& value, ParcelWriter& out) {
    { value.WriteTo(out) } -> std::same_as<void>;
};

template <typename T>
concept WirePrimitive = std::is_arithmetic_v<T> || std::is_enum_v<T> ||
    std::same_as<T, std::string_view> || std::same_as<T, std::u16string_view>;

template <typename T>
struct IsOptional : std::false_type {};

template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {};

template <typename T>
struct IsVector : std::false_type {};

template <typename T, typename Allocator>
struct IsVector<std::vector<T, Allocator>> : std::true_type {};

template <typename T, typename Function>
void ForEachField(const T& value, Function&& function) {
    if constexpr (requires { std::tuple_size<T>::value; }) {
        std::apply([&](const auto&... fields) {
            (function(fields), ...);
        }, value);
    } else {
        static_assert(sizeof(T) == 0,
            "C++20 has no general aggregate reflection; provide a structured-binding ForEachField overload");
    }
}

template <typename T>
void WriteAidlValue(ParcelWriter& out, const T& value) {
    if constexpr (CustomSerializable<T>) {
        value.WriteTo(out);
    } else if constexpr (std::same_as<T, bool>) {
        out.WriteU32(value ? 1u : 0u);
    } else if constexpr (std::integral<T>) {
        if constexpr (sizeof(T) <= sizeof(uint32_t)) out.WriteU32(static_cast<uint32_t>(value));
        else out.WriteU64(static_cast<uint64_t>(value));
    } else if constexpr (std::floating_point<T>) {
        if constexpr (sizeof(T) <= sizeof(float)) out.WriteF32(static_cast<float>(value));
        else out.WriteF64(static_cast<double>(value));
    } else if constexpr (std::is_enum_v<T>) {
        WriteAidlValue(out, static_cast<std::underlying_type_t<T>>(value));
    } else if constexpr (std::same_as<T, std::string_view>) {
        out.WriteString8(value);
    } else if constexpr (std::same_as<T, std::u16string_view>) {
        out.WriteString16(value);
    } else if constexpr (IsOptional<T>::value) {
        if (!value) {
            out.WriteU32(0);
            return;
        }
        out.WriteU32(1);
        WriteAidlValue(out, *value);
    } else if constexpr (IsVector<T>::value) {
        out.WriteU32(static_cast<uint32_t>(value.size()));
        if constexpr (std::same_as<typename T::value_type, bool>) {
            for (const bool element : value) WriteAidlValue(out, element);
        } else {
            for (const auto& element : value) WriteAidlValue(out, element);
        }
    } else if constexpr (std::is_aggregate_v<T> && !WirePrimitive<T>) {
        ForEachField(value, [&](const auto& field) { WriteAidlValue(out, field); });
    } else {
        static_assert(sizeof(T) == 0, "No Binder Parcel serializer for this type");
    }
}

} // namespace winand::ipc::binder
