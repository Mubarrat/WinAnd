#include "winand/binder/services/display_manager.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>

namespace winand::ipc::binder {

std::optional<DisplayInfo> BuiltinDisplayManager::GetDisplayInfo(int32_t display_id) {
    if (display_id != 0) return std::nullopt;

    const uint32_t width = static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CXSCREEN)));
    const uint32_t height = static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CYSCREEN)));
    DisplayInfo info{};
    info.flags = 1u << 10; // Display.FLAG_TOUCH_FEEDBACK_DISABLED: this host has no audio service.
    info.appWidth = width;
    info.appHeight = height;
    info.smallestNominalAppWidth = width;
    info.smallestNominalAppHeight = height;
    info.largestNominalAppWidth = width;
    info.largestNominalAppHeight = height;
    info.logicalWidth = width;
    info.logicalHeight = height;
    return info;
}

std::vector<int32_t> BuiltinDisplayManager::GetDisplayIds(bool include_disabled) {
    static_cast<void>(include_disabled);
    return {0};
}

bool BuiltinDisplayManager::IsUidPresentOnDisplay(int32_t uid, int32_t display_id) {
    static_cast<void>(uid);
    static_cast<void>(display_id);
    return true;
}

int32_t BuiltinDisplayManager::GetPreferredWideGamutColorSpaceId() {
    return 0;
}

std::optional<uint32_t> BuiltinDisplayManager::GetUserPreferredDisplayMode(
        int32_t display_id) {
    static_cast<void>(display_id);
    return std::nullopt;
}

std::optional<uint32_t> BuiltinDisplayManager::GetSystemPreferredDisplayMode(
        int32_t display_id) {
    static_cast<void>(display_id);
    return std::nullopt;
}

std::vector<int32_t> BuiltinDisplayManager::GetSupportedHdrOutputTypes() {
    return {};
}

std::optional<OverlayProperties> BuiltinDisplayManager::GetOverlaySupport() {
    return OverlayProperties{};
}

bool BuiltinDisplayManager::RegisterCallback(ParcelReader& reader,
                                             ParcelWriter& writer,
                                             std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    // The virtual display is static for the app session; the framework also
    // uses transaction 7 for callback registration with an event mask.
    writer.WriteU32(0); // AIDL no-exception reply; listener callbacks are not retained.
    return true;
}

bool BuiltinDisplayManager::SetDisplayIdToMirror(ParcelReader& reader,
                                                 ParcelWriter& writer,
                                                 std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // Mirroring is owned by the desktop host.
    return true;
}

bool BuiltinDisplayManager::RequestDisplayModes(ParcelReader& reader,
                                                ParcelWriter& writer,
                                                std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // No guest display mode policy yet.
    return true;
}

} // namespace winand::ipc::binder
