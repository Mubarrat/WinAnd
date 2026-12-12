#pragma once

#include "winand/binder/parcel.hpp"
#include "winand/desktop_state.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace winand::ipc::binder {

// TaskInfo parcel order follows android.app.TaskInfo.writeTaskToParcel in the
// staged AOSP framework (build 17087704, Android 17 QPR2). Structured
// parcelable list elements follow the generated AIDL proxy framing used
// elsewhere in this codebase: presence word, size word, then fields.
inline void WriteI32(ParcelWriter& writer, int32_t value) {
    writer.WriteU32(static_cast<uint32_t>(value));
}

// Identity strings are validated ASCII by DesktopState; widen trivially and
// reuse the packed UTF-16 writer (length, code units, terminator, padding).
inline void WriteIdentityString16(ParcelWriter& writer, const std::string& value) {
    std::u16string widened;
    widened.reserve(value.size());
    for (const char character : value) {
        widened.push_back(static_cast<char16_t>(static_cast<unsigned char>(character)));
    }
    writer.WriteString16(std::u16string_view(widened));
}

inline void WriteNullString16(ParcelWriter& writer) {
    writer.WriteU32(UINT32_MAX);
}

inline void WriteComponentName(ParcelWriter& writer, const std::string& package_name,
                               const std::string& class_name) {
    WriteIdentityString16(writer, package_name);
    WriteIdentityString16(writer, class_name);
}

inline void WriteNullComponentName(ParcelWriter& writer) {
    // ComponentName.writeToParcel(null, out) writes a single null string.
    WriteNullString16(writer);
}

inline void WriteTypedNull(ParcelWriter& writer) {
    writer.WriteU32(0);
}

inline void WriteTypedRect(ParcelWriter& writer, int32_t left, int32_t top,
                           int32_t right, int32_t bottom) {
    writer.WriteU32(1);
    WriteI32(writer, left);
    WriteI32(writer, top);
    WriteI32(writer, right);
    WriteI32(writer, bottom);
}

inline int32_t AndroidWindowingMode(winand::ipc::DesktopWindowingMode mode) {
    // WindowConfiguration.WINDOWING_MODE_FREEFORM / _FULLSCREEN.
    return mode == winand::ipc::DesktopWindowingMode::Freeform ? 5 : 1;
}

inline void WriteWindowConfiguration(ParcelWriter& writer,
                                     winand::ipc::DesktopBounds bounds,
                                     winand::ipc::DesktopWindowingMode mode) {
    WriteI32(writer, bounds.left);
    WriteI32(writer, bounds.top);
    WriteI32(writer, bounds.right);
    WriteI32(writer, bounds.bottom);
    WriteTypedRect(writer, bounds.left, bounds.top, bounds.right, bounds.bottom);
    WriteI32(writer, bounds.left);
    WriteI32(writer, bounds.top);
    WriteI32(writer, bounds.right);
    WriteI32(writer, bounds.bottom);
    WriteI32(writer, AndroidWindowingMode(mode));
    WriteI32(writer, 1); // ACTIVITY_TYPE_STANDARD.
    WriteI32(writer, 0); // alwaysOnTop.
    WriteI32(writer, 0); // rotation.
    WriteI32(writer, 0); // displayRotation.
}

inline void WriteConfiguration(ParcelWriter& writer,
                               winand::ipc::DesktopBounds bounds,
                               winand::ipc::DesktopWindowingMode mode) {
    writer.WriteF32(1.0f); // fontScale.
    WriteI32(writer, 0);   // mcc.
    WriteI32(writer, 0);   // mnc.
    writer.WriteU32(1);    // Non-null empty LocaleList.
    writer.WriteString8({});
    WriteI32(writer, 0); // userSetLocale.
    for (int index = 0; index < 9; ++index) WriteI32(writer, 0);
    const int32_t width_dp = (bounds.right - bounds.left) * 160 / 96;
    const int32_t height_dp = (bounds.bottom - bounds.top) * 160 / 96;
    const int32_t smallest_dp = width_dp < height_dp ? width_dp : height_dp;
    WriteI32(writer, 0); // uiMode.
    WriteI32(writer, width_dp);
    WriteI32(writer, height_dp);
    WriteI32(writer, smallest_dp);
    WriteI32(writer, 160); // densityDpi.
    WriteI32(writer, width_dp);
    WriteI32(writer, height_dp);
    WriteI32(writer, smallest_dp);
    WriteWindowConfiguration(writer, bounds, mode);
    WriteI32(writer, 0); // assetsSeq.
    WriteI32(writer, 0); // seq.
    WriteI32(writer, 0); // fontWeightAdjustment.
    WriteI32(writer, 0); // grammaticalGender.
}

// Writes one TaskInfo (without a RunningTaskInfo id prefix). Token is a null
// binder object: TaskInfo.token only carries an IWindowContainerToken, for
// which WinAnd has no backing node yet; the binder offset is recorded so the
// broker can translate it like any other binder object on the wire.
inline void WriteTaskInfo(ParcelWriter& writer,
                          const winand::ipc::DesktopTaskSnapshot& task,
                          std::vector<uint64_t>& binder_offsets) {
    WriteI32(writer, 0); // userId: single-user WinAnd runtime.
    WriteI32(writer, static_cast<int32_t>(task.task_id));
    WriteI32(writer, 0); // effectiveUid: no Android uid model in broker.
    WriteI32(writer, static_cast<int32_t>(task.generation));
    WriteI32(writer, static_cast<int32_t>(task.display_id));
    writer.WriteU32(task.visible ? 1 : 0); // isRunning.
    WriteTypedNull(writer);                // baseIntent.

    std::string package = task.package_name;
    std::string component;
    if (!task.activity_stack.empty()) {
        component = task.activity_stack.front();
        const auto slash = component.find('/');
        if (slash != std::string::npos) component = component.substr(slash + 1);
    }
    WriteComponentName(writer, package, component);
    WriteComponentName(writer, package, component);
    WriteNullComponentName(writer);
    WriteComponentName(writer, package, component);
    writer.WriteU32(0); // isRealActivityAppLockEnabled.

    WriteI32(writer, static_cast<int32_t>(task.activity_stack.size()));
    writer.WriteI64(0); // lastActiveTime.
    WriteTypedNull(writer); // taskDescription.

    // supportsMultiWindow / supportsMultiWindowWithoutConstraints.
    writer.WriteU32(task.windowing_mode == winand::ipc::DesktopWindowingMode::Freeform ? 1 : 0);
    writer.WriteU32(0);
    WriteI32(writer, 2); // resizeMode = RESIZEABLE (freeform-capable default).
    WriteConfiguration(writer, task.bounds, task.windowing_mode);

    binder_offsets.push_back(writer.WriteNullBinder()); // token.

    WriteI32(writer, 1); // topActivityType = ACTIVITY_TYPE_STANDARD.
    WriteTypedNull(writer); // pictureInPictureParams.
    writer.WriteU32(0); // shouldDockBigOverlays.
    WriteI32(writer, -1); // launchIntoPipHostTaskId.
    WriteI32(writer, -1); // lastParentTaskIdBeforePip.
    WriteTypedNull(writer); // displayCutoutInsets.
    WriteTypedNull(writer); // topActivityInfo.
    writer.WriteU32(task.windowing_mode == winand::ipc::DesktopWindowingMode::Freeform ? 1 : 0);
    WriteI32(writer, 0); // minWidth.
    WriteI32(writer, 0); // minHeight.
    WriteI32(writer, 0); // defaultMinSize.
    WriteI32(writer, 0); // launchCookies: empty binder list.
    WriteTypedNull(writer); // positionInParent.
    WriteI32(writer, -1); // parentTaskId.
    writer.WriteU32(task.focused ? 1 : 0);
    writer.WriteU32(task.visible ? 1 : 0);
    writer.WriteU32(task.visible ? 1 : 0); // isVisibleRequested.
    writer.WriteU32(0); // isTopActivityNoDisplay.
    writer.WriteU32(task.visible ? 0 : 1); // isSleeping.
    WriteTypedNull(writer); // mTopActivityLocusId.
    WriteI32(writer, 0); // displayAreaFeatureId.
    writer.WriteU32(0); // isTopActivityTransparent.
    writer.WriteU32(0); // isActivityStackTransparent.
    WriteTypedNull(writer); // lastNonFullscreenBounds.
    writer.WriteU32(0); // leafTaskBoundsFromOptions.
    WriteTypedNull(writer); // capturedLink.
    writer.WriteI64(0); // capturedLinkTimestamp.
    WriteI32(writer, 0); // requestedVisibleTypes.
    writer.WriteI64(0); // topActivityRequestOpenInBrowserEducationTimestamp.
    WriteTypedNull(writer); // appCompatTaskInfo.
    writer.WriteU32(0); // parentTaskHasNoContent.
    WriteTypedNull(writer); // topActivityMainWindowFrame.
    writer.WriteU32(task.focused ? 1 : 0); // isInteractive.
}

inline void WriteRunningTaskInfo(ParcelWriter& writer,
                                 const winand::ipc::DesktopTaskSnapshot& task,
                                 std::vector<uint64_t>& binder_offsets) {
    WriteI32(writer, static_cast<int32_t>(task.task_id)); // deprecated id == taskId.
    WriteTaskInfo(writer, task, binder_offsets);
}

inline void WriteRootTaskInfo(ParcelWriter& writer,
                              const winand::ipc::DesktopTaskSnapshot& task,
                              std::vector<uint64_t>& binder_offsets) {
    WriteTypedRect(writer, task.bounds.left, task.bounds.top, task.bounds.right,
                   task.bounds.bottom);
    writer.WriteU32(1);
    WriteI32(writer, static_cast<int32_t>(task.task_id));
    writer.WriteU32(1);
    WriteIdentityString16(writer, task.package_name);
    writer.WriteU32(1);
    WriteTypedRect(writer, task.bounds.left, task.bounds.top, task.bounds.right,
                   task.bounds.bottom);
    writer.WriteU32(1);
    WriteI32(writer, 0); // childTaskUserIds.
    writer.WriteU32(task.visible ? 1 : 0);
    WriteI32(writer, 0); // position.
    WriteTaskInfo(writer, task, binder_offsets);
}

} // namespace winand::ipc::binder
