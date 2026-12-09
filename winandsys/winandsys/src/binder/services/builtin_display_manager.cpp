#include "winand/binder/services/display_manager.hpp"

#include <windows.h>

#include <algorithm>

namespace winand::ipc::binder {

std::optional<DisplayInfo> BuiltinDisplayManager::Handle(
    GetDisplayInfo, int32_t display_id) {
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

std::vector<int32_t> BuiltinDisplayManager::Handle(
    GetDisplayIds, bool include_disabled) {
    static_cast<void>(include_disabled);
    return {0};
}

bool BuiltinDisplayManager::Handle(IsUidPresentOnDisplay, int32_t uid, int32_t display_id) {
    static_cast<void>(uid);
    static_cast<void>(display_id);
    return false;
}

int32_t BuiltinDisplayManager::Handle(GetPreferredWideGamutColorSpaceId) {
    return 0; // ColorSpace.Named.SRGB.
}

std::optional<uint32_t> BuiltinDisplayManager::Handle(
    GetUserPreferredDisplayMode, int32_t display_id) {
    static_cast<void>(display_id);
    return std::nullopt;
}

std::optional<uint32_t> BuiltinDisplayManager::Handle(
    GetSystemPreferredDisplayMode, int32_t display_id) {
    static_cast<void>(display_id);
    return std::nullopt;
}

std::vector<int32_t> BuiltinDisplayManager::Handle(GetSupportedHdrOutputTypes) {
    return {};
}

std::optional<OverlayProperties> BuiltinDisplayManager::Handle(GetOverlaySupport) {
    return OverlayProperties{};
}

bool BuiltinDisplayManager::HandleRaw(uint32_t code, ParcelReader& reader,
                                      ParcelWriter& writer) {
    static_cast<void>(reader);
    switch (code) {
    case 4: // registerCallback: the virtual display is static for the app session.
    case 5: // registerCallbackWithEventMask: no changes can occur without a display backend.
    case 7: // Staged framework uses transaction 7 for callback registration with an event mask.
        writer.WriteU32(0); // AIDL no-exception reply; listener callbacks are not retained.
        return true;
    case 53: // setDisplayIdToMirror: mirroring is owned by the desktop host.
    case 62: // requestDisplayModes: no guest display mode policy yet.
        writer.WriteU32(0);
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
