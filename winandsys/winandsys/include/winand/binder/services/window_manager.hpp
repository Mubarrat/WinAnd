#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

struct HasNavigationBar : AidlMethod<
    "android.view.IWindowManager", 74, bool, int32_t> {};

struct HideTransientBars : AidlOnewayMethod<
    "android.view.IWindowManager", 70, int32_t> {};

struct SetRecentsVisibility : AidlOnewayMethod<
    "android.view.IWindowManager", 71, bool> {};

class BuiltinWindowManager final : public AidlService<
    BuiltinWindowManager,
    "android.view.IWindowManager",
    HideTransientBars, SetRecentsVisibility, HasNavigationBar> {
public:
    static void Handle(HideTransientBars, int32_t display_id);
    static void Handle(SetRecentsVisibility, bool visible);
    static bool Handle(HasNavigationBar, int32_t display_id);
    static bool ReplyWithController(uint32_t code, std::span<const std::byte> parcel,
                                    uint32_t session_handle,
                                    std::vector<std::byte>& result,
                                    uint64_t& data_size, uint64_t& offsets_size,
                                    uint64_t& offsets_offset);
};

class BuiltinWindowSession final : public AidlService<
    BuiltinWindowSession, "android.view.IWindowSession"> {
    using Base = AidlService<BuiltinWindowSession, "android.view.IWindowSession">;

public:
    static bool Reply(uint32_t code, std::span<const std::byte> parcel,
                      std::vector<std::byte>& result);
};

} // namespace winand::ipc::binder
