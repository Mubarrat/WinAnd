#pragma once

#include "winand/binder/aggregate.hpp"

#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace winand::ipc::binder {

struct DisplayInfo {
    uint32_t layerStack = 0;
    uint32_t flags = 0;
    uint32_t type = 1;
    uint32_t displayId = 0;
    uint32_t displayGroupId = 0;
    NullParcelable displayAddress{};
    NullParcelable deviceProductInfo{};
    std::string_view name = "WinAnd Virtual Display";
    uint32_t appWidth = 0;
    uint32_t appHeight = 0;
    uint32_t smallestNominalAppWidth = 0;
    uint32_t smallestNominalAppHeight = 0;
    uint32_t largestNominalAppWidth = 0;
    uint32_t largestNominalAppHeight = 0;
    uint32_t logicalWidth = 0;
    uint32_t logicalHeight = 0;
    NullU32 displayCutout{};
    uint32_t rotation = 0;
    uint32_t modeId = 0;
    float renderFrameRate = 60.0f;
    uint32_t hasArrSupport = 0;
    NullParcelable frameRateCategoryRate{};
    std::vector<float> supportedRefreshRates{60.0f};
    NullU32 frameRateVelocityMapping{};
    uint32_t defaultModeId = 0;
    uint32_t userPreferredModeId = 0;
    std::vector<uint32_t> supportedModes{};
    uint32_t colorMode = 0;
    std::vector<uint32_t> supportedColorModes{0};
    NullParcelable hdrCapabilities{};
    uint32_t isForceSdr = 0;
    uint32_t minimalPostProcessingSupported = 0;
    uint32_t logicalDensityDpi = 160;
    float physicalXDpi = 160.0f;
    float physicalYDpi = 160.0f;
    int64_t appVsyncOffsetNanos = 0;
    int64_t presentationDeadlineNanos = 16'666'667;
    uint32_t state = 2;
    uint32_t committedState = 2;
    uint32_t ownerUid = 0;
    NullU32 ownerPackageName{};
    std::string_view uniqueId = "local:0";
    uint32_t removeMode = 0;
    float refreshRateOverride = 0.0f;
    float brightnessMinimum = 0.05f;
    float brightnessMaximum = 1.0f;
    float brightnessDefault = 0.5f;
    float brightnessDim = 0.1f;
    NullObj roundedCorners{};
    std::vector<uint32_t> userDisabledHdrTypes{};
    uint32_t installOrientation = 0;
    NullObj displayShape{};
    NullObj refreshRateRange{};
    float hdrSdrRatio = std::numeric_limits<float>::quiet_NaN();
    NullU32 thermalRefreshRateThrottling{};
    NullU32 thermalBrightnessThrottlingDataId{};
    uint32_t canHostTasks = 0;
};

template <typename Function>
void ForEachField(const DisplayInfo& info, Function&& function) {
    const auto& [
        layerStack, flags, type, displayId, displayGroupId,
        displayAddress, deviceProductInfo, name,
        appWidth, appHeight, smallestNominalAppWidth, smallestNominalAppHeight,
        largestNominalAppWidth, largestNominalAppHeight, logicalWidth, logicalHeight,
        displayCutout, rotation, modeId, renderFrameRate, hasArrSupport,
        frameRateCategoryRate, supportedRefreshRates, frameRateVelocityMapping,
        defaultModeId, userPreferredModeId, supportedModes, colorMode, supportedColorModes,
        hdrCapabilities, isForceSdr, minimalPostProcessingSupported, logicalDensityDpi,
        physicalXDpi, physicalYDpi, appVsyncOffsetNanos, presentationDeadlineNanos,
        state, committedState, ownerUid, ownerPackageName, uniqueId, removeMode,
        refreshRateOverride, brightnessMinimum, brightnessMaximum, brightnessDefault,
        brightnessDim, roundedCorners, userDisabledHdrTypes, installOrientation,
        displayShape, refreshRateRange, hdrSdrRatio, thermalRefreshRateThrottling,
        thermalBrightnessThrottlingDataId, canHostTasks
    ] = info;
    (function(layerStack), function(flags), function(type), function(displayId),
     function(displayGroupId), function(displayAddress), function(deviceProductInfo),
     function(name), function(appWidth), function(appHeight),
     function(smallestNominalAppWidth), function(smallestNominalAppHeight),
     function(largestNominalAppWidth), function(largestNominalAppHeight),
     function(logicalWidth), function(logicalHeight), function(displayCutout),
     function(rotation), function(modeId), function(renderFrameRate),
     function(hasArrSupport), function(frameRateCategoryRate),
     function(supportedRefreshRates), function(frameRateVelocityMapping),
     function(defaultModeId), function(userPreferredModeId), function(supportedModes),
     function(colorMode), function(supportedColorModes), function(hdrCapabilities),
     function(isForceSdr), function(minimalPostProcessingSupported),
     function(logicalDensityDpi), function(physicalXDpi), function(physicalYDpi),
     function(appVsyncOffsetNanos), function(presentationDeadlineNanos), function(state),
     function(committedState), function(ownerUid), function(ownerPackageName),
     function(uniqueId), function(removeMode), function(refreshRateOverride),
     function(brightnessMinimum), function(brightnessMaximum), function(brightnessDefault),
     function(brightnessDim), function(roundedCorners), function(userDisabledHdrTypes),
     function(installOrientation), function(displayShape), function(refreshRateRange),
     function(hdrSdrRatio), function(thermalRefreshRateThrottling),
     function(thermalBrightnessThrottlingDataId), function(canHostTasks));
}

struct OverlayProperties {
    uint32_t emptyNativeObject = 0;
};

template <typename Function>
void ForEachField(const OverlayProperties& properties, Function&& function) {
    const auto& [emptyNativeObject] = properties;
    function(emptyNativeObject);
}

} // namespace winand::ipc::binder
