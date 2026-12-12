#include "winand/binder/services/window_manager.hpp"

#include "winand/binder/commands.hpp"

#include <cstring>

namespace winand::ipc::binder {

void BuiltinWindowManager::HideTransientBars(int32_t display_id) {
    static_cast<void>(display_id);
}

void BuiltinWindowManager::SetRecentsVisibility(bool visible) {
    static_cast<void>(visible);
}

bool BuiltinWindowManager::HasNavigationBar(int32_t display_id) {
    static_cast<void>(display_id);
    return false;
}

bool WindowManagerGetInitialDisplaySize(ParcelReader& reader, ParcelWriter& writer,
                                        std::vector<std::byte>& result,
                                        uint32_t related_handle, uint32_t caller_pid,
                                        BuiltinReplyContext& context,
                                        BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    const auto display_id = reader.ReadI32();
    if (!display_id || *display_id.value < 0) return false;
    const auto [width, height] =
        context.DesktopDisplaySize(static_cast<uint32_t>(*display_id.value));
    writer.WriteU32(0);
    writer.WriteU32(width); // out Point.x
    writer.WriteU32(height); // out Point.y
    metadata.data_size = result.size();
    return true;
}

bool WindowManagerGetWindowingMode(ParcelReader& reader, ParcelWriter& writer,
                                   std::vector<std::byte>& result,
                                   uint32_t related_handle, uint32_t caller_pid,
                                   BuiltinReplyContext& context,
                                   BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    const auto display_id = reader.ReadI32();
    if (!display_id || *display_id.value < 0) return false;
    writer.WriteU32(0);
    writer.WriteU32(static_cast<uint32_t>(
        context.GetDesktopWindowingMode(static_cast<uint32_t>(*display_id.value))));
    metadata.data_size = result.size();
    return true;
}

bool WindowManagerSetWindowingMode(ParcelReader& reader, ParcelWriter& writer,
                                   std::vector<std::byte>& result,
                                   uint32_t related_handle, uint32_t caller_pid,
                                   BuiltinReplyContext& context,
                                   BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    const auto display_id = reader.ReadI32();
    const auto windowing_mode = reader.ReadI32();
    if (!display_id || !windowing_mode || *display_id.value < 0 ||
        !context.SetDesktopWindowingMode(
            static_cast<uint32_t>(*display_id.value), *windowing_mode.value)) {
        return false;
    }
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool WindowManagerIsEligibleForDesktopMode(ParcelReader& reader,
                                           ParcelWriter& writer,
                                           std::vector<std::byte>& result,
                                           uint32_t related_handle,
                                           uint32_t caller_pid,
                                           BuiltinReplyContext& context,
                                           BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    const auto display_id = reader.ReadI32();
    if (!display_id || *display_id.value < 0) return false;
    writer.WriteU32(0);
    writer.WriteU32(*display_id.value == 0 ? 1 : 0);
    metadata.data_size = result.size();
    return true;
}

bool WindowManagerGetPossibleDisplayInfo(ParcelReader& reader, ParcelWriter& writer,
                                         std::vector<std::byte>& result,
                                         uint32_t related_handle, uint32_t caller_pid,
                                         BuiltinReplyContext& context,
                                         BuiltinReplyMetadata& metadata) {
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    // Android 17 IWindowManager transaction table (AIDL declaration order):
    // 115=getPossibleDisplayInfo. One desktop-capable display 0, no virtual
    // displays yet.
    const auto display_id = reader.ReadI32();
    if (!display_id || *display_id.value != 0) return false;
    const auto [width, height] = context.DesktopDisplaySize(0);
    writer.WriteU32(0);
    writer.WriteU32(1); // One DisplayInfo.
    writer.WriteU32(1); // Non-null DisplayInfo element.
    const size_t size_word_offset = result.size();
    writer.WriteU32(0); // Generated structured-parcelable size.
    writer.WriteU32(0); // layerStack.
    writer.WriteU32(0); // flags.
    writer.WriteU32(0); // type (built-in).
    writer.WriteU32(0); // displayId.
    writer.WriteU32(0); // displayGroupId.
    writer.WriteU32(0); // address (null parcelable).
    writer.WriteU32(0); // deviceProductInfo (null parcelable).
    writer.WriteString8("WinAnd Desktop");
    writer.WriteU32(width); // appWidth.
    writer.WriteU32(height); // appHeight.
    writer.WriteU32(width);
    writer.WriteU32(height);
    writer.WriteU32(width);
    writer.WriteU32(height);
    writer.WriteU32(width); // logicalWidth.
    writer.WriteU32(height); // logicalHeight.
    writer.WriteU32(0); // displayCutout: DisplayCutout.NO_CUTOUT.
    writer.WriteU32(0); // rotation.
    writer.WriteU32(0); // modeId.
    writer.WriteF32(60.0f); // renderFrameRate.
    writer.WriteU32(0); // hasArrSupport.
    writer.WriteU32(0); // frameRateCategoryRate (null).
    writer.WriteU32(1);
    writer.WriteF32(60.0f); // supportedRefreshRates[0].
    writer.WriteU32(0); // frameRateVelocityMapping: empty typed list.
    writer.WriteU32(0); // defaultModeId.
    writer.WriteU32(0); // userPreferredModeId.
    writer.WriteU32(1); // supportedModes count.
    // android.view.Display.Mode parcel order.
    writer.WriteU32(0); // modeId.
    writer.WriteU32(0); // parentModeId.
    writer.WriteU32(0); // sfModeId.
    writer.WriteU32(0); // flags.
    writer.WriteU32(width);
    writer.WriteU32(height);
    writer.WriteF32(60.0f); // peakRefreshRate.
    writer.WriteF32(60.0f); // vsyncRate.
    writer.WriteU32(0); // alternativeRefreshRates count.
    writer.WriteU32(0); // supportedHdrTypes count.
    writer.WriteU32(0); // colorMode.
    writer.WriteU32(0); // supportedColorModes count.
    writer.WriteU32(0); // hdrCapabilities (null).
    writer.WriteU32(0); // isForceSdr.
    writer.WriteU32(0); // minimalPostProcessingSupported.
    writer.WriteU32(160); // logicalDensityDpi.
    writer.WriteF32(96.0f); // physicalXDpi.
    writer.WriteF32(96.0f); // physicalYDpi.
    writer.WriteI64(0); // appVsyncOffsetNanos.
    writer.WriteI64(0); // presentationDeadlineNanos.
    writer.WriteU32(2); // state = ON.
    writer.WriteU32(2); // committedState = ON.
    writer.WriteU32(0); // ownerUid.
    writer.WriteString8({});
    writer.WriteString8("local:0");
    writer.WriteU32(0); // removeMode.
    writer.WriteF32(0.0f); // refreshRateOverride.
    writer.WriteF32(0.0f); // brightnessMinimum.
    writer.WriteF32(1.0f); // brightnessMaximum.
    writer.WriteF32(1.0f); // brightnessDefault.
    writer.WriteF32(0.0f); // brightnessDim.
    writer.WriteU32(0); // roundedCorners (null typed object).
    writer.WriteU32(0); // userDisabledHdrTypes count.
    writer.WriteU32(0); // installOrientation.
    writer.WriteU32(0); // displayShape (null typed object).
    writer.WriteU32(0); // layoutLimitedRefreshRate (null).
    writer.WriteU32(0); // appRequestRenderRefreshRateRange (null).
    writer.WriteF32(1.0f); // hdrSdrRatio.
    writer.WriteU32(0); // thermalRefreshRateThrottling (null sparse array).
    writer.WriteString8({}); // thermalBrightnessThrottlingDataId.
    writer.WriteU32(1); // canHostTasks.
    const uint32_t parcelable_size =
        static_cast<uint32_t>(result.size() - size_word_offset);
    std::memcpy(result.data() + size_word_offset, &parcelable_size,
                sizeof(parcelable_size));
    metadata.data_size = result.size();
    return true;
}

namespace {

bool WriteOpenSessionReply(ParcelReader& reader,
                           std::vector<std::byte>& result,
                           uint32_t session_handle,
                           uint64_t& data_size, uint64_t& offsets_size,
                           uint64_t& offsets_offset) {
    if (!session_handle) return false;
    const auto type = reader.ReadU32();
    const auto flags = reader.ReadU32();
    const auto binder = reader.ReadU64();
    const auto cookie = reader.ReadU64();
    if (!type || !flags || !binder || !cookie ||
        (*type.value != kernel::binder_object_type &&
         *type.value != kernel::handle_object_type) ||
        (*flags.value & ~kernel::flat_binder_flag_valid_mask) != 0 ||
        !*binder.value) {
        return false;
    }

    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    const auto object_offset = writer.WriteBinderHandle(session_handle);
    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    writer.WriteU64(object_offset);
    return true;
}

} // namespace

bool WindowManagerOpenSession(ParcelReader& reader, ParcelWriter& writer,
                              std::vector<std::byte>& result,
                              uint32_t related_handle, uint32_t caller_pid,
                              BuiltinReplyContext& context,
                              BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    return WriteOpenSessionReply(reader, result, related_handle,
                                 metadata.data_size, metadata.offsets_size,
                                 metadata.offsets_offset);
}

bool BuiltinWindowManager::ReplyWithController(
    uint32_t code, std::span<const std::byte> parcel, uint32_t session_handle,
    std::vector<std::byte>& result, uint64_t& data_size, uint64_t& offsets_size,
    uint64_t& offsets_offset) {
    // Android 17 IWindowManager transaction table (AIDL declaration order):
    // 4=openSession, 5=getInitialDisplaySize, 6=getBaseDisplaySize,
    // 67=hideTransientBars, 68=setRecentsVisibility, 71=hasNavigationBar,
    // 96=getWindowingMode, 97=setWindowingMode, 103=isEligibleForDesktopMode,
    // 115=getPossibleDisplayInfo.
    if (code != 4) {
        const bool replied = Reply(code, parcel, result);
        if (replied) data_size = result.size();
        return replied;
    }
    if (!session_handle) return false;

    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.view.IWindowManager">())
        return false;

    result.clear();
    return WriteOpenSessionReply(reader, result, session_handle, data_size,
                                 offsets_size, offsets_offset);
}

} // namespace winand::ipc::binder
