#pragma once

#include "winand/binder/aidl_service.hpp"
#include "winand/binder/services/display_info.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace winand::ipc::binder {

class BuiltinDisplayManager final
    : public AidlService<BuiltinDisplayManager,
                         "android.hardware.display.IDisplayManager"> {
public:
    static std::optional<DisplayInfo> GetDisplayInfo(int32_t display_id);
    static std::vector<int32_t> GetDisplayIds(bool include_disabled);
    static bool IsUidPresentOnDisplay(int32_t uid, int32_t display_id);
    static int32_t GetPreferredWideGamutColorSpaceId();
    static std::optional<uint32_t> GetUserPreferredDisplayMode(int32_t display_id);
    static std::optional<uint32_t> GetSystemPreferredDisplayMode(int32_t display_id);
    static std::vector<int32_t> GetSupportedHdrOutputTypes();
    static std::optional<OverlayProperties> GetOverlaySupport();

    static constexpr auto methods = std::tuple<
        method<1, &BuiltinDisplayManager::GetDisplayInfo>,
        method<2, &BuiltinDisplayManager::GetDisplayIds>,
        method<3, &BuiltinDisplayManager::IsUidPresentOnDisplay>,
        method<39, &BuiltinDisplayManager::GetPreferredWideGamutColorSpaceId>,
        method<42, &BuiltinDisplayManager::GetUserPreferredDisplayMode>,
        method<43, &BuiltinDisplayManager::GetSystemPreferredDisplayMode>,
        method<47, &BuiltinDisplayManager::GetSupportedHdrOutputTypes>,
        method<54, &BuiltinDisplayManager::GetOverlaySupport>>{};

    static bool RegisterCallback(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool SetDisplayIdToMirror(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool RequestDisplayModes(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<4, &BuiltinDisplayManager::RegisterCallback>,
        raw_method<5, &BuiltinDisplayManager::RegisterCallback>,
        raw_method<7, &BuiltinDisplayManager::RegisterCallback>,
        raw_method<53, &BuiltinDisplayManager::SetDisplayIdToMirror>,
        raw_method<62, &BuiltinDisplayManager::RequestDisplayModes>>{};
};

} // namespace winand::ipc::binder
