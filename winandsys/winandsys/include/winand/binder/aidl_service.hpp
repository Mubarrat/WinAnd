#pragma once

#include "winand/binder/aggregate.hpp"
#include "winand/binder/aidl.hpp"
#include "winand/binder/builtin_reply_context.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace winand::ipc::binder {

// Built-in AIDL service pattern.
//
// A service names one handler function per implemented transaction and
// registers it once with its transaction code:
//
//     static std::optional<DisplayInfo> GetDisplayInfo(int32_t display_id);
//
//     static constexpr auto methods = std::tuple<
//         method<1, &BuiltinDisplayManager::GetDisplayInfo>>{};
//
// Definitions then read naturally:
//
//     std::optional<DisplayInfo> BuiltinDisplayManager::GetDisplayInfo(
//         int32_t display_id) { ... }
//
// Argument and return types are taken from the handler signature, so each
// signature is written exactly once. One no-exception word precedes every
// non-oneway reply; oneway handlers return void and write nothing.
//
// Transactions whose arguments are not yet modeled as C++ types register in
// `raw_methods` instead. A raw handler receives the ParcelReader positioned
// after the verified interface token, a ParcelWriter at the reply start, and
// a binder-offset sink for reply object offsets. The dispatcher appends the
// recorded offsets after the reply data for every entry point. The handler
// owns the whole reply including the no-exception word and returns false to
// reject the request:
//
//     static bool QueryProperty(ParcelReader& reader, ParcelWriter& writer,
//                               std::vector<uint64_t>& binder_offsets);
//
//     raw_method<211, &BuiltinPackageManager::QueryProperty>
//
// Transactions that need broker state register in `context_methods`. The
// handler receives the reader after the token, the writer at the reply
// start, the reply vector it wraps (for context operations that append
// directly), the packet's related handle, the caller PID, the broker
// context, and the reply metadata, so it can emit Binder handles, record
// offsets, and publish data/offsets sizes itself:
//
//     static bool StartActivity(ParcelReader& reader, ParcelWriter& writer,
//                               std::vector<std::byte>& result,
//                               uint32_t related_handle, uint32_t caller_pid,
//                               BuiltinReplyContext& context,
//                               BuiltinReplyMetadata& metadata);
//
//     context_method<1, &ActivityTaskStartActivity>
//
// Interface and ping transactions are answered by the base class for every
// tier. Codes must be unique across all tiers of one service. The context
// entry point consults the context table first, then the typed and raw
// tables (appending any recorded binder offsets), so mixed services need no
// handwritten long-form overrides; a service with caller-specific fallback
// behavior may still override it explicitly.

template <typename Tuple>
struct ReadParcelTuple;

template <typename... Args>
struct ReadParcelTuple<std::tuple<Args...>> {
    static std::optional<std::tuple<Args...>> Read(ParcelReader& reader) {
        return reader.template ReadTuple<Args...>();
    }
};

namespace detail {

template <typename Service>
consteval auto EffectiveMethods() {
    if constexpr (requires { Service::methods; }) {
        return Service::methods;
    } else {
        return std::tuple<>{};
    }
}

template <typename Service>
using EffectiveMethodsOf = decltype(EffectiveMethods<Service>());

template <typename Service>
consteval auto EffectiveRawMethods() {
    if constexpr (requires { Service::raw_methods; }) {
        return Service::raw_methods;
    } else {
        return std::tuple<>{};
    }
}

template <typename Service>
using EffectiveRawMethodsOf = decltype(EffectiveRawMethods<Service>());

template <typename Service>
consteval auto EffectiveContextMethods() {
    if constexpr (requires { Service::context_methods; }) {
        return Service::context_methods;
    } else {
        return std::tuple<>{};
    }
}

template <typename Service>
using EffectiveContextMethodsOf = decltype(EffectiveContextMethods<Service>());

template <typename Tuple>
struct UniqueCodesOf;

template <typename... Entries>
struct UniqueCodesOf<std::tuple<Entries...>>
    : std::bool_constant<UniqueCodes<Entries...>()> {};

} // namespace detail

// The methods tuples are resolved inside the dispatch functions, not at
// class scope: instantiating the detection while Derived is still incomplete
// (which is the case when this base is completed as part of the derived class
// definition) would cache the empty-tuple result.
template <typename Derived, FixedString Descriptor>
class AidlService {
public:
    static constexpr uint32_t interface_transaction = binder::interface_transaction;
    static constexpr uint32_t ping_transaction = binder::ping_transaction;

private:
    template <typename Tuple>
    struct CodeList;

    template <typename... Entries>
    struct CodeList<std::tuple<Entries...>> {
        static constexpr std::array<uint32_t, sizeof...(Entries)> values{Entries::code...};
    };

    template <typename TupleSlice, typename... Others>
    static consteval bool CodesDisjoint() {
        constexpr auto mine = CodeList<TupleSlice>::values;
        bool disjoint = true;
        (([&] {
             for (const uint32_t code : CodeList<Others>::values) {
                 bool present = false;
                 for (const uint32_t other : mine) present = present || other == code;
                 disjoint = disjoint && !present;
             }
         }()), ...);
        return disjoint;
    }

    static void VerifyUniqueCodes() {
        static_assert(detail::UniqueCodesOf<detail::EffectiveMethodsOf<Derived>>::value,
                      "AIDL transaction codes must be unique");
        static_assert(detail::UniqueCodesOf<detail::EffectiveRawMethodsOf<Derived>>::value,
                      "AIDL transaction codes must be unique");
        static_assert(detail::UniqueCodesOf<detail::EffectiveContextMethodsOf<Derived>>::value,
                      "AIDL transaction codes must be unique");
        static_assert(CodesDisjoint<detail::EffectiveMethodsOf<Derived>,
                      detail::EffectiveRawMethodsOf<Derived>,
                      detail::EffectiveContextMethodsOf<Derived>>());
        static_assert(CodesDisjoint<detail::EffectiveRawMethodsOf<Derived>,
                      detail::EffectiveMethodsOf<Derived>,
                      detail::EffectiveContextMethodsOf<Derived>>());
        static_assert(CodesDisjoint<detail::EffectiveContextMethodsOf<Derived>,
                      detail::EffectiveMethodsOf<Derived>,
                      detail::EffectiveRawMethodsOf<Derived>>());
    }

    template <typename Entry>
    static bool InvokeTyped(ParcelReader& reader, ParcelWriter& writer) {
        auto arguments = ReadParcelTuple<typename Entry::args_type>::Read(reader);
        if (!arguments) return false;

        if constexpr (Entry::one_way) {
            static_assert(std::is_void_v<typename Entry::return_type>,
                          "one-way AIDL methods must return void");
            std::apply(Entry::handler, std::move(*arguments));
        } else {
            writer.WriteU32(0); // The AIDL no-exception header appears once per reply.
            if constexpr (std::is_void_v<typename Entry::return_type>) {
                std::apply(Entry::handler, std::move(*arguments));
            } else {
                auto result = std::apply(Entry::handler, std::move(*arguments));
                WriteAidlValue(writer, result);
            }
        }
        return true;
    }

    template <typename Entry>
    static bool InvokeRawEntry(ParcelReader& reader, ParcelWriter& writer,
                               std::vector<uint64_t>& binder_offsets) {
        return Entry::handler(reader, writer, binder_offsets);
    }

    template <typename Entry>
    static bool InvokeContext(ParcelReader& reader, ParcelWriter& writer,
                              std::vector<std::byte>& result,
                              uint32_t related_handle, uint32_t caller_pid,
                              BuiltinReplyContext& context,
                              BuiltinReplyMetadata& metadata) {
        return Entry::handler(reader, writer, result, related_handle, caller_pid,
                              context, metadata);
    }

    template <typename... Entries>
    static consteval auto BuildTypedTable(std::tuple<Entries...>*) {
        using Fn = bool (*)(ParcelReader&, ParcelWriter&, std::vector<uint64_t>&);
        std::array<std::pair<uint32_t, Fn>, sizeof...(Entries)> entries{
            {std::pair<uint32_t, Fn>{Entries::code,
                [](ParcelReader& reader, ParcelWriter& writer,
                   std::vector<uint64_t>&) {
                    return InvokeTyped<Entries>(reader, writer);
                }}...}};
        std::sort(entries.begin(), entries.end(),
                  [](const auto& left, const auto& right) {
                      return left.first < right.first;
                  });
        return entries;
    }

    template <typename... Entries>
    static consteval auto BuildRawTable(std::tuple<Entries...>*) {
        using Fn = bool (*)(ParcelReader&, ParcelWriter&, std::vector<uint64_t>&);
        std::array<std::pair<uint32_t, Fn>, sizeof...(Entries)> entries{
            {std::pair<uint32_t, Fn>{Entries::code, &InvokeRawEntry<Entries>}...}};
        std::sort(entries.begin(), entries.end(),
                  [](const auto& left, const auto& right) {
                      return left.first < right.first;
                  });
        return entries;
    }

    template <typename... Entries>
    static consteval auto BuildContextTable(std::tuple<Entries...>*) {
        using Fn = bool (*)(ParcelReader&, ParcelWriter&, std::vector<std::byte>&,
                            uint32_t, uint32_t, BuiltinReplyContext&,
                            BuiltinReplyMetadata&);
        std::array<std::pair<uint32_t, Fn>, sizeof...(Entries)> entries{
            {std::pair<uint32_t, Fn>{Entries::code, &InvokeContext<Entries>}...}};
        std::sort(entries.begin(), entries.end(),
                  [](const auto& left, const auto& right) {
                      return left.first < right.first;
                  });
        return entries;
    }

    static const auto& TypedTable() {
        static constexpr auto table = BuildTypedTable(
            (detail::EffectiveMethodsOf<Derived>*)nullptr);
        return table;
    }

    static const auto& RawTable() {
        static constexpr auto table = BuildRawTable(
            (detail::EffectiveRawMethodsOf<Derived>*)nullptr);
        return table;
    }

    static const auto& ContextTable() {
        static constexpr auto table = BuildContextTable(
            (detail::EffectiveContextMethodsOf<Derived>*)nullptr);
        return table;
    }

    template <typename Table>
    static auto FindInTable(const Table& table, uint32_t code) {
        return std::lower_bound(table.begin(), table.end(), code,
            [](const auto& entry, uint32_t requested) {
                return entry.first < requested;
            });
    }

    static void AppendBinderOffsets(std::vector<std::byte>& result,
                                    const std::vector<uint64_t>& binder_offsets,
                                    uint64_t& offsets_size, uint64_t& offsets_offset) {
        if (binder_offsets.empty()) {
            offsets_size = 0;
            offsets_offset = 0;
            return;
        }
        offsets_size = binder_offsets.size() * sizeof(uint64_t);
        while (result.size() % alignof(uint64_t)) result.push_back(std::byte{0});
        offsets_offset = result.size();
        for (const uint64_t offset : binder_offsets) {
            const auto* bytes = reinterpret_cast<const std::byte*>(&offset);
            result.insert(result.end(), bytes, bytes + sizeof(offset));
        }
    }

    static bool DispatchTypedOrRaw(uint32_t code, ParcelReader& reader,
                                   ParcelWriter& writer,
                                   std::vector<uint64_t>& binder_offsets) {
        const auto& typed = TypedTable();
        const auto typed_found = FindInTable(typed, code);
        if (typed_found != typed.end() && typed_found->first == code)
            return typed_found->second(reader, writer, binder_offsets);

        const auto& raw = RawTable();
        const auto raw_found = FindInTable(raw, code);
        if (raw_found != raw.end() && raw_found->first == code)
            return raw_found->second(reader, writer, binder_offsets);
        return false;
    }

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

        VerifyUniqueCodes();
        std::vector<uint64_t> binder_offsets;
        const bool replied = DispatchTypedOrRaw(code, reader, writer, binder_offsets);
        if (!replied) return false;
        uint64_t offsets_size = 0, offsets_offset = 0;
        AppendBinderOffsets(result, binder_offsets, offsets_size, offsets_offset);
        return true;
    }

    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
                                 std::vector<std::byte>& result,
                                 uint32_t related_handle, uint32_t caller_pid,
                                 BuiltinReplyContext& context,
                                 BuiltinReplyMetadata& metadata) {
        result.clear();
        metadata.data_size = 0;
        metadata.offsets_size = 0;
        metadata.offsets_offset = 0;
        ParcelWriter writer(result);
        if (code == interface_transaction) {
            writer.WriteString16(Descriptor.view());
            metadata.data_size = result.size();
            return true;
        }
        if (code == ping_transaction) return true;

        ParcelReader reader(parcel);
        if (!reader.template VerifyInterfaceToken<Descriptor>()) return false;

        VerifyUniqueCodes();
        const auto& table = ContextTable();
        const auto found = FindInTable(table, code);
        if (found != table.end() && found->first == code) {
            return found->second(reader, writer, result, related_handle, caller_pid,
                                  context, metadata);
        }

        // Mixed services route their remaining codes through the typed and
        // raw tables; recorded binder offsets are appended after the data
        // and published through the metadata like the controller path.
        std::vector<uint64_t> binder_offsets;
        if (!DispatchTypedOrRaw(code, reader, writer, binder_offsets)) return false;
        metadata.data_size = result.size();
        AppendBinderOffsets(result, binder_offsets, metadata.offsets_size,
                            metadata.offsets_offset);
        return true;
    }

    static bool ReplyWithController(uint32_t code,
                                    std::span<const std::byte> parcel,
                                    uint32_t related_handle,
                                    std::vector<std::byte>& result,
                                    uint64_t& data_size, uint64_t& offsets_size,
                                    uint64_t& offsets_offset) {
        (void)related_handle;
        result.clear();
        data_size = 0;
        offsets_size = 0;
        offsets_offset = 0;
        ParcelWriter writer(result);
        if (code == interface_transaction) {
            writer.WriteString16(Descriptor.view());
            data_size = result.size();
            return true;
        }
        if (code == ping_transaction) return true;

        ParcelReader reader(parcel);
        if (!reader.template VerifyInterfaceToken<Descriptor>()) return false;

        VerifyUniqueCodes();
        std::vector<uint64_t> binder_offsets;
        if (!DispatchTypedOrRaw(code, reader, writer, binder_offsets)) return false;
        data_size = result.size();
        AppendBinderOffsets(result, binder_offsets, offsets_size, offsets_offset);
        return true;
    }
};

} // namespace winand::ipc::binder
