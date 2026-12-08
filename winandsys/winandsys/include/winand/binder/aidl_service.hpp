#pragma once

#include "winand/binder/aggregate.hpp"
#include "winand/binder/aidl.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace winand::ipc::binder {

template <typename Tuple>
struct ReadParcelTuple;

template <typename... Args>
struct ReadParcelTuple<std::tuple<Args...>> {
    static std::optional<std::tuple<Args...>> Read(ParcelReader& reader) {
        return reader.template ReadTuple<Args...>();
    }
};

template <typename Derived, FixedString Descriptor, typename... Methods>
class AidlService {
    static_assert(UniqueCodes<Methods...>(), "AIDL transaction codes must be unique");
    static_assert(((Methods::descriptor.view() == Descriptor.view()) && ...),
                  "AIDL method descriptor does not match its interface");

public:
    static constexpr uint32_t interface_transaction = binder::interface_transaction;
    static constexpr uint32_t ping_transaction = binder::ping_transaction;

private:
    struct DispatchEntry {
        uint32_t code;
        bool (*invoke)(ParcelReader&, ParcelWriter&);
    };

    template <typename Method>
    static bool Invoke(ParcelReader& reader, ParcelWriter& writer) {
        auto arguments = ReadParcelTuple<typename Method::args_type>::Read(reader);
        if (!arguments) return false;

        constexpr bool one_way = [] {
            if constexpr (requires { Method::one_way; }) return Method::one_way;
            return false;
        }();
        if constexpr (one_way) {
            static_assert(std::is_void_v<typename Method::return_type>,
                          "one-way AIDL methods must return void");
            std::apply([](auto&&... args) {
                Derived::Handle(Method{}, std::forward<decltype(args)>(args)...);
            }, std::move(*arguments));
        } else {
            writer.WriteU32(0); // The AIDL no-exception header appears once per reply.
            if constexpr (std::is_void_v<typename Method::return_type>) {
                std::apply([](auto&&... args) {
                    Derived::Handle(Method{}, std::forward<decltype(args)>(args)...);
                }, std::move(*arguments));
            } else {
                auto result = std::apply([](auto&&... args) {
                    return Derived::Handle(Method{}, std::forward<decltype(args)>(args)...);
                }, std::move(*arguments));
                WriteAidlValue(writer, result);
            }
        }
        return true;
    }

    static consteval auto BuildDispatchTable() {
        std::array<DispatchEntry, sizeof...(Methods)> entries{{
            DispatchEntry{Methods::code, &Invoke<Methods>}...}};
        std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
            return left.code < right.code;
        });
        return entries;
    }

    inline static constexpr auto dispatch_table = BuildDispatchTable();

public:
    static bool Reply(uint32_t code, std::span<const std::byte> parcel,
                      std::vector<std::byte>& result) {
        result.clear();
        ParcelWriter writer(result);
        if (code == interface_transaction) {
            writer.WriteString16(Descriptor.view());
            return true;
        }
        if (code == ping_transaction) return true;

        ParcelReader reader(parcel);
        if (!reader.template VerifyInterfaceToken<Descriptor>()) return false;
        const auto method = std::lower_bound(dispatch_table.begin(), dispatch_table.end(), code,
            [](const DispatchEntry& entry, uint32_t requested) {
                return entry.code < requested;
            });
        if (method != dispatch_table.end() && method->code == code)
            return method->invoke(reader, writer);
        if constexpr (requires {
            { Derived::HandleRaw(code, reader, writer) } -> std::same_as<bool>;
        }) {
            return Derived::HandleRaw(code, reader, writer);
        }
        return false;
    }
};

} // namespace winand::ipc::binder
