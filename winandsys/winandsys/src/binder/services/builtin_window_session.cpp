#include "winand/binder/services/window_manager.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>

namespace winand::ipc::binder {
namespace {

constexpr int32_t initial_sequence = std::numeric_limits<int32_t>::min();

uint32_t DisplayDimension(int metric) {
    return static_cast<uint32_t>(std::max(1, GetSystemMetrics(metric)));
}

void WriteRect(ParcelWriter& writer, uint32_t width, uint32_t height) {
    writer.WriteU32(0);
    writer.WriteU32(0);
    writer.WriteU32(width);
    writer.WriteU32(height);
}

void WriteWindowConfiguration(ParcelWriter& writer,
                              uint32_t width, uint32_t height) {
    WriteRect(writer, width, height); // mBounds
    writer.WriteU32(0);               // Nullable mAppBounds
    WriteRect(writer, width, height); // mMaxBounds
    for (unsigned index = 0; index < 5; ++index) writer.WriteU32(0);
}

void WriteConfiguration(ParcelWriter& writer,
                        uint32_t width, uint32_t height) {
    writer.WriteF32(1.0f); // fontScale
    writer.WriteU32(0);    // mcc
    writer.WriteU32(0);    // mnc
    writer.WriteU32(1);    // Non-null empty LocaleList.
    writer.WriteString8({});
    writer.WriteU32(0);    // userSetLocale

    // Touch, keyboard, navigation, orientation, screen layout, and color mode.
    for (unsigned index = 0; index < 9; ++index) writer.WriteU32(0);

    const auto width_dp = width * 160 / 96;
    const auto height_dp = height * 160 / 96;
    writer.WriteU32(0); // uiMode
    writer.WriteU32(width_dp);
    writer.WriteU32(height_dp);
    writer.WriteU32((std::min)(width_dp, height_dp));
    writer.WriteU32(160); // densityDpi
    writer.WriteU32(width_dp); // compatScreenWidthDp
    writer.WriteU32(height_dp); // compatScreenHeightDp
    writer.WriteU32((std::min)(width_dp, height_dp));

    WriteWindowConfiguration(writer, width, height);
    writer.WriteU32(0); // assetsSeq
    writer.WriteU32(0); // seq
    writer.WriteU32(0); // fontWeightAdjustment
    writer.WriteU32(0); // grammatical gender
}

void WriteWindowRelayoutResult(ParcelWriter& writer,
                              uint32_t width, uint32_t height) {
    // android.window.ClientWindowFrames
    WriteRect(writer, width, height); // frame
    WriteRect(writer, width, height); // displayFrame
    WriteRect(writer, width, height); // parentFrame
    writer.WriteU32(0);               // attachedFrame is null
    writer.WriteU32(0);               // isParentFrameClippedByDisplayCutout
    writer.WriteF32(1.0f);            // compatScale
    writer.WriteU32(static_cast<uint32_t>(initial_sequence));

    // android.util.MergedConfiguration: global, override, merged.
    WriteConfiguration(writer, width, height);
    WriteConfiguration(writer, width, height);
    WriteConfiguration(writer, width, height);

    // android.view.InsetsState
    WriteRect(writer, width, height); // displayFrame
    writer.WriteU32(0); // DisplayCutout.NO_CUTOUT
    writer.WriteU32(1); // RoundedCorners object
    writer.WriteU32(0); // RoundedCorners.NO_ROUNDED_CORNERS
    WriteRect(writer, 0, 0); // roundedCornerFrame
    writer.WriteU32(1); // PrivacyIndicatorBounds object
    writer.WriteU32(4); // Four nullable rotation bounds
    for (unsigned index = 0; index < 4; ++index) writer.WriteU32(0);
    writer.WriteU32(0); // PrivacyIndicatorBounds rotation
    writer.WriteU32(1); // DisplayShape object
    writer.WriteU32(4); // DisplayShape.TYPE_NONE
    writer.WriteU32(UINT32_MAX); // null display unique ID
    writer.WriteU32(0); // physical width
    writer.WriteU32(0); // physical height
    writer.WriteU32(0); // isRound
    writer.WriteU32(UINT32_MAX); // null spec
    writer.WriteF32(0.0f); // spec ratio
    for (unsigned index = 0; index < 5; ++index) writer.WriteU32(0);
    writer.WriteF32(1.0f); // scale
    writer.WriteU32(static_cast<uint32_t>(initial_sequence));
    writer.WriteU32(0); // no InsetsSources

    // Nullable InsetsSourceControl.Array is present and has no controls.
    writer.WriteU32(1);
    writer.WriteU32(UINT32_MAX);
    writer.WriteU32(static_cast<uint32_t>(initial_sequence));
    writer.WriteU32(0); // syncSeqId
    writer.WriteU32(0); // activityWindowInfo is null
    writer.WriteU32(0); // usesSyncedInsetsAnimation
}

bool HasValidWindowSessionRequest(uint32_t code, ParcelReader& reader) {
    if (code == 3) return reader.Remaining() >= sizeof(uint32_t);
    if (code == 2) return reader.Remaining() >= 24 + sizeof(uint32_t);
    if (code == 4) return reader.Remaining() >= 24 + 16 * sizeof(uint32_t);
    if (code == 5) return reader.Remaining() >= 24 + 16 * sizeof(uint32_t);
    if (code == 6 || code == 7 || code == 9 || code == 10)
        return reader.Remaining() >= 24;
    if (code == 8) return reader.Remaining() >= 24;
    // Android 17 calls these one-way updates as part of attaching and updating
    // a ViewRootImpl. The window binder is 24 bytes and the nullable callback
    // parcelable contributes at least its 32-bit presence marker.
    if (code == 37) return reader.Remaining() >= 24 + sizeof(uint32_t);
    // InputTransferToken and the nullable callback parcelable are typed objects.
    if (code == 38) return reader.Remaining() >= 2 * sizeof(uint32_t);
    return false;
}

} // namespace

bool BuiltinWindowSession::Reply(uint32_t code,
                                std::span<const std::byte> parcel,
                                std::vector<std::byte>& result) {
    if ((code < 2 || code > 10) && code != 37 && code != 38)
        return Base::Reply(code, parcel, result);

    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.view.IWindowSession">() ||
        !HasValidWindowSessionRequest(code, reader)) {
        return false;
    }

    result.clear();
    ParcelWriter writer(result);
    if (code == 5 || code == 6 || code == 7 || code == 9 || code == 10 ||
        code == 37 || code == 38)
        return true;

    writer.WriteU32(0); // AIDL no-exception marker.
    if (code == 2) {
        // Android 17 r2 returns a structured AddWindowResult parcelable rather than
        // the older int return plus out InputChannel/WindowRelayoutResult values.
        writer.WriteU32(1); // Non-null AddWindowResult.
        const auto parcelable_start = result.size();
        writer.WriteU32(0); // Generated AIDL structured-parcelable size.
        writer.WriteU32(1); // Non-null relayoutResult.
        const auto width = DisplayDimension(SM_CXSCREEN);
        const auto height = DisplayDimension(SM_CYSCREEN);
        WriteWindowRelayoutResult(writer, width, height);
        writer.WriteU32(0); // No input channel; ViewRootImpl permits this.
        writer.WriteU32(1); // inTouchMode
        writer.WriteU32(1); // appVisible
        writer.WriteU32(0); // ADD_OKAY
        const auto parcelable_size = static_cast<uint32_t>(result.size() - parcelable_start);
        std::memcpy(result.data() + parcelable_start, &parcelable_size,
                    sizeof(parcelable_size));
    } else if (code == 3) {
        return true;
    } else if (code == 4) {
        writer.WriteU32(0); // No relayout flags are set.
    } else if (code == 8) {
        writer.WriteU32(0); // outOfMemory = false
        return true;
    }

    if (code == 4) {
        const auto width = DisplayDimension(SM_CXSCREEN);
        const auto height = DisplayDimension(SM_CYSCREEN);
        // Android 17 r2 declares relayout(..., in SurfaceControl,
        // out @nullable WindowRelayoutResult). The generated AIDL proxy reads
        // this out parameter directly; it has no typed-object presence marker.
        WriteWindowRelayoutResult(writer, width, height);
    }
    return true;
}

} // namespace winand::ipc::binder
