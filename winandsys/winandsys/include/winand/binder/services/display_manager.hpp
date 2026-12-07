#pragma once

#include "winand/binder/aidl_service.hpp"
#include "winand/binder/services/display_info.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace winand::ipc::binder {

struct GetDisplayInfo : AidlMethod<
    "android.hardware.display.IDisplayManager", 1, std::optional<DisplayInfo>, int32_t> {};
struct GetDisplayIds : AidlMethod<
    "android.hardware.display.IDisplayManager", 2, std::vector<int32_t>, bool> {};
struct IsUidPresentOnDisplay : AidlMethod<
    "android.hardware.display.IDisplayManager", 3, bool, int32_t, int32_t> {};
struct GetPreferredWideGamutColorSpaceId : AidlMethod<
    "android.hardware.display.IDisplayManager", 39, int32_t> {};
struct GetUserPreferredDisplayMode : AidlMethod<
    "android.hardware.display.IDisplayManager", 42, std::optional<uint32_t>, int32_t> {};
struct GetSystemPreferredDisplayMode : AidlMethod<
    "android.hardware.display.IDisplayManager", 43, std::optional<uint32_t>, int32_t> {};
struct GetSupportedHdrOutputTypes : AidlMethod<
    "android.hardware.display.IDisplayManager", 47, std::vector<int32_t>> {};
struct GetOverlaySupport : AidlMethod<
    "android.hardware.display.IDisplayManager", 54, std::optional<OverlayProperties>> {};

class BuiltinDisplayManager final : public AidlService<
    BuiltinDisplayManager,
    "android.hardware.display.IDisplayManager",
    GetDisplayInfo,
    GetDisplayIds,
    IsUidPresentOnDisplay,
    GetPreferredWideGamutColorSpaceId,
    GetUserPreferredDisplayMode,
    GetSystemPreferredDisplayMode,
    GetSupportedHdrOutputTypes,
    GetOverlaySupport> {
public:
    static constexpr std::u16string_view descriptor =
        u"android.hardware.display.IDisplayManager";
    static constexpr uint32_t interface_transaction = UINT32_C(0x5f4e5446);
    static constexpr uint32_t ping_transaction = UINT32_C(0x5f504e47);

    static std::optional<DisplayInfo> Handle(GetDisplayInfo, int32_t display_id);
    static std::vector<int32_t> Handle(GetDisplayIds, bool include_disabled);
    static bool Handle(IsUidPresentOnDisplay, int32_t uid, int32_t display_id);
    static int32_t Handle(GetPreferredWideGamutColorSpaceId);
    static std::optional<uint32_t> Handle(GetUserPreferredDisplayMode, int32_t display_id);
    static std::optional<uint32_t> Handle(GetSystemPreferredDisplayMode, int32_t display_id);
    static std::vector<int32_t> Handle(GetSupportedHdrOutputTypes);
    static std::optional<OverlayProperties> Handle(GetOverlaySupport);

    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
