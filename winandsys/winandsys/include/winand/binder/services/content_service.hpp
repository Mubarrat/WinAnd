#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

struct ContentUri {
    std::string_view value;

    static ParcelResult<ContentUri> ReadParcel(ParcelReader& reader) {
        const auto present = reader.ReadI32();
        if (!present) return {std::nullopt, present.error};
        if (*present.value == 0) return {ContentUri{}, ParcelError::none};
        if (*present.value != 1)
            return {std::nullopt, ParcelError::invalid_value};
        const auto type = reader.ReadI32();
        if (!type) return {std::nullopt, type.error};
        if (*type.value < 1 || *type.value > 3)
            return {std::nullopt, ParcelError::invalid_value};
        const auto value = reader.ReadString8();
        if (!value) return {std::nullopt, value.error};
        return {ContentUri{*value.value}, ParcelError::none};
    }
};

struct ContentObserverBinder {
    uint32_t type{};
    uint32_t flags{};
    uint64_t binder{};
    uint64_t cookie{};

    static ParcelResult<ContentObserverBinder> ReadParcel(ParcelReader& reader) {
        const auto type = reader.ReadU32();
        const auto flags = reader.ReadU32();
        const auto binder = reader.ReadU64();
        const auto cookie = reader.ReadU64();
        if (!type || !flags || !binder || !cookie)
            return {std::nullopt, ParcelError::truncated};
        if (*type.value != kernel::binder_object_type &&
            *type.value != kernel::handle_object_type)
            return {std::nullopt, ParcelError::invalid_value};
        return {ContentObserverBinder{*type.value, *flags.value, *binder.value,
                                      *cookie.value},
                ParcelError::none};
    }
};

struct UnregisterContentObserver : AidlMethod<
    "android.content.IContentService", 1, void, ContentObserverBinder> {};
struct RegisterContentObserver : AidlMethod<
    "android.content.IContentService", 2, void, ContentUri, bool,
    ContentObserverBinder, int32_t, int32_t> {};

class BuiltinContentService final : public AidlService<
    BuiltinContentService,
    "android.content.IContentService",
    UnregisterContentObserver,
    RegisterContentObserver> {
public:
    static void Handle(UnregisterContentObserver, ContentObserverBinder observer);
    static void Handle(RegisterContentObserver, ContentUri uri,
                       bool notify_for_descendants, ContentObserverBinder observer,
                       int32_t user_handle, int32_t target_sdk_version);
};

} // namespace winand::ipc::binder
