#pragma once

#include "winand/binder/fixed_string.hpp"
#include "winand/binder/commands.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

namespace winand::ipc::binder {

enum class ParcelError : uint8_t {
    none,
    truncated,
    invalid_length,
    invalid_terminator,
    invalid_value,
};

template <typename T>
struct ParcelResult {
    std::optional<T> value;
    ParcelError error{ParcelError::truncated};

    constexpr explicit operator bool() const noexcept { return value.has_value(); }
};

template <typename T>
struct IsParcelOptional : std::false_type {};

template <typename T>
struct IsParcelOptional<std::optional<T>> : std::true_type {
    using value_type = T;
};

template <typename T>
struct IsParcelVector : std::false_type {};

template <typename T, typename Allocator>
struct IsParcelVector<std::vector<T, Allocator>> : std::true_type {
    using value_type = T;
};

class ParcelReader final {
public:
    explicit ParcelReader(std::span<const std::byte> bytes, size_t offset = 0) noexcept
        : bytes_(bytes), offset_(offset) {}

    ParcelResult<uint32_t> ReadU32() noexcept {
        return ReadScalar<uint32_t>();
    }

    ParcelResult<uint64_t> ReadU64() noexcept {
        return ReadScalar<uint64_t>();
    }

    ParcelResult<int32_t> ReadI32() noexcept {
        return ReadScalar<int32_t>();
    }

    ParcelResult<int64_t> ReadI64() noexcept {
        return ReadScalar<int64_t>();
    }

    ParcelResult<float> ReadF32() noexcept {
        return ReadScalar<float>();
    }

    ParcelResult<double> ReadF64() noexcept {
        return ReadScalar<double>();
    }

    ParcelResult<std::optional<std::u16string_view>> ReadNullableString16() noexcept {
        const auto length = ReadI32();
        if (!length) return {};
        if (*length.value == -1)
            return {std::optional<std::u16string_view>{}, ParcelError::none};
        if (*length.value < 0 || *length.value > 1024)
            return {std::nullopt, ParcelError::invalid_length};
        const size_t byte_count = static_cast<size_t>(*length.value) * sizeof(char16_t);
        if (byte_count > bytes_.size() - offset_ ||
            bytes_.size() - offset_ - byte_count < sizeof(char16_t)) return {};
        const auto* text = reinterpret_cast<const char16_t*>(bytes_.data() + offset_);
        char16_t terminator{};
        std::memcpy(&terminator, bytes_.data() + offset_ + byte_count, sizeof(terminator));
        if (terminator != 0) return {std::nullopt, ParcelError::invalid_terminator};
        const auto view = std::u16string_view(text, static_cast<size_t>(*length.value));
        offset_ += byte_count + sizeof(char16_t);
        offset_ = (offset_ + 3) & ~size_t{3};
        if (offset_ > bytes_.size()) return {};
        return {std::optional<std::u16string_view>{view}, ParcelError::none};
    }

    ParcelResult<std::u16string_view> ReadString16() noexcept {
        const auto value = ReadNullableString16();
        if (!value) return {std::nullopt, value.error};
        if (!*value.value) return {std::nullopt, ParcelError::invalid_value};
        return {**value.value, ParcelError::none};
    }

    ParcelResult<std::string_view> ReadString8() noexcept {
        const auto length = ReadI32();
        if (!length) return {};
        if (*length.value < 0 || *length.value > 1'048'576)
            return {std::nullopt, ParcelError::invalid_length};
        const size_t count = static_cast<size_t>(*length.value);
        if (count >= bytes_.size() - offset_) return {};
        const char* text = reinterpret_cast<const char*>(bytes_.data() + offset_);
        if (text[count] != '\0') return {std::nullopt, ParcelError::invalid_terminator};
        const std::string_view value(text, count);
        offset_ += count + 1;
        offset_ = (offset_ + 3) & ~size_t{3};
        if (offset_ > bytes_.size()) return {};
        return {value, ParcelError::none};
    }

    template <FixedString Descriptor>
    bool VerifyInterfaceToken() noexcept {
        const auto strict_mode = ReadU32();
        const auto work_source = ReadU32();
        const auto marker = ReadU32();
        const auto descriptor = ReadString16();
        if (!strict_mode || !work_source || !marker || !descriptor ||
            *marker.value != kernel::system_interface_token) return false;
        constexpr auto expected = Descriptor.view();
        if (descriptor.value->size() != expected.size()) return false;
        for (size_t index = 0; index < expected.size(); ++index) {
            if ((*descriptor.value)[index] != static_cast<char16_t>(expected[index])) return false;
        }
        return true;
    }

    template <typename T>
    ParcelResult<T> ReadValue() {
        if constexpr (std::same_as<T, bool>) {
            const auto value = ReadU32();
            if (!value) return {};
            return {static_cast<bool>(*value.value), ParcelError::none};
        } else if constexpr (std::is_enum_v<T>) {
            using Underlying = std::underlying_type_t<T>;
            auto value = ReadValue<Underlying>();
            if (!value) return {std::nullopt, value.error};
            return {static_cast<T>(*value.value), ParcelError::none};
        } else if constexpr (std::integral<T> && sizeof(T) <= sizeof(uint32_t)) {
            const auto value = ReadU32();
            if (!value) return {std::nullopt, value.error};
            return {static_cast<T>(*value.value), ParcelError::none};
        } else if constexpr (std::integral<T> && sizeof(T) <= sizeof(uint64_t)) {
            const auto value = ReadU64();
            if (!value) return {std::nullopt, value.error};
            return {static_cast<T>(*value.value), ParcelError::none};
        } else if constexpr (std::same_as<T, float>) {
            return ReadF32();
        } else if constexpr (std::same_as<T, double>) {
            return ReadF64();
        } else if constexpr (std::same_as<T, std::string_view>) {
            return ReadString8();
        } else if constexpr (std::same_as<T, std::u16string_view>) {
            return ReadString16();
        } else if constexpr (IsParcelOptional<T>::value) {
            const auto present = ReadU32();
            if (!present) return {std::nullopt, present.error};
            if (*present.value == 0) return {T{}, ParcelError::none};
            if (*present.value != 1) return {std::nullopt, ParcelError::invalid_value};
            auto value = ReadValue<typename IsParcelOptional<T>::value_type>();
            if (!value) return {std::nullopt, value.error};
            return {T{std::move(*value.value)}, ParcelError::none};
        } else if constexpr (IsParcelVector<T>::value) {
            const auto length = ReadU32();
            if (!length) return {std::nullopt, length.error};
            constexpr uint32_t max_elements = 1'048'576;
            if (*length.value > max_elements ||
                *length.value > Remaining() / sizeof(uint32_t))
                return {std::nullopt, ParcelError::invalid_length};
            T values;
            values.reserve(*length.value);
            for (uint32_t index = 0; index < *length.value; ++index) {
                auto value = ReadValue<typename IsParcelVector<T>::value_type>();
                if (!value) return {std::nullopt, value.error};
                values.push_back(std::move(*value.value));
            }
            return {std::move(values), ParcelError::none};
        } else if constexpr (requires(ParcelReader& reader) {
            { T::ReadParcel(reader) } -> std::same_as<ParcelResult<T>>;
        }) {
            return T::ReadParcel(*this);
        } else {
            static_assert(!sizeof(T), "Unsupported AIDL Parcel argument type");
        }
    }

    template <typename... Args>
    std::optional<std::tuple<Args...>> ReadTuple() {
        std::tuple<std::optional<Args>...> values;
        bool valid = true;
        [&]<size_t... Index>(std::index_sequence<Index...>) {
            ([&] {
                auto value = ReadValue<Args>();
                if (value) std::get<Index>(values) = std::move(*value.value);
                else valid = false;
            }(), ...);
        }(std::index_sequence_for<Args...>{});
        if (!valid) return std::nullopt;
        return [&]<size_t... Index>(std::index_sequence<Index...>) {
            return std::tuple<Args...>{std::move(*std::get<Index>(values))...};
        }(std::index_sequence_for<Args...>{});
    }

    size_t offset() const noexcept { return offset_; }
    size_t Remaining() const noexcept {
        return offset_ <= bytes_.size() ? bytes_.size() - offset_ : 0;
    }
    bool Skip(size_t size) noexcept {
        if (size > Remaining()) return false;
        offset_ += size;
        return true;
    }

private:
    template <typename T>
    ParcelResult<T> ReadScalar() noexcept {
        if (offset_ > bytes_.size() || sizeof(T) > bytes_.size() - offset_) return {};
        T value{};
        std::memcpy(&value, bytes_.data() + offset_, sizeof(T));
        offset_ += sizeof(T);
        return {value, ParcelError::none};
    }

    std::span<const std::byte> bytes_;
    size_t offset_{};
};

class ParcelWriter final {
public:
    explicit ParcelWriter(std::vector<std::byte>& bytes) noexcept : bytes_(bytes) {}

    std::vector<std::byte>& bytes() noexcept { return bytes_; }
    size_t size() const noexcept { return bytes_.size(); }

    void WriteU32(uint32_t value) { Append(value); }
    void WriteU64(uint64_t value) { Append(value); }
    uint64_t WriteBinderHandle(uint32_t handle,
        uint32_t stability = kernel::stability_system) {
        const uint64_t object_offset = bytes_.size();
        WriteU32(kernel::handle_object_type);
        WriteU32(0); // Binder flags.
        WriteU64(handle);
        WriteU64(0); // Handle objects do not carry a process-local cookie.
        WriteU32(stability);
        return object_offset;
    }
    uint64_t WriteNullBinder() {
        const uint64_t object_offset = bytes_.size();
        WriteU32(kernel::binder_object_type);
        WriteU32(0);
        WriteU64(0);
        WriteU64(0);
        WriteU32(kernel::stability_none);
        return object_offset;
    }
    void WriteI64(int64_t value) { Append(value); }
    void WriteF32(float value) { Append(std::bit_cast<uint32_t>(value)); }
    void WriteF64(double value) { Append(std::bit_cast<uint64_t>(value)); }

    void WriteString8(std::string_view value) {
        WriteU32(static_cast<uint32_t>(value.size()));
        AppendBytes(value.data(), value.size());
        bytes_.push_back(std::byte{0});
        Align4();
    }

    void WriteString16(std::u16string_view value) {
        WriteU32(static_cast<uint32_t>(value.size()));
        AppendBytes(value.data(), value.size() * sizeof(char16_t));
        Append(char16_t{});
        Align4();
    }

    void WriteString16(std::string_view value) {
        WriteU32(static_cast<uint32_t>(value.size()));
        for (const char character : value) {
            const char16_t code_unit = static_cast<unsigned char>(character);
            Append(code_unit);
        }
        Append(char16_t{});
        Align4();
    }

    void Align4() {
        while (bytes_.size() % 4) bytes_.push_back(std::byte{0});
    }

private:
    template <typename T>
    void Append(T value) {
        const auto* data = reinterpret_cast<const std::byte*>(&value);
        bytes_.insert(bytes_.end(), data, data + sizeof(value));
    }

    void AppendBytes(const void* data, size_t size) {
        const auto* bytes = static_cast<const std::byte*>(data);
        bytes_.insert(bytes_.end(), bytes, bytes + size);
    }

    std::vector<std::byte>& bytes_;
};

} // namespace winand::ipc::binder
