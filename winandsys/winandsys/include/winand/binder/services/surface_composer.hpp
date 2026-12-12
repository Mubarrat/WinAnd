#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

class BuiltinSurfaceComposer;
class BuiltinDisplayEventConnection;
class BuiltinSurfaceComposerClient;
class BuiltinSurfaceLayer;

bool SurfaceComposerCreateClient(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t connection_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool SurfaceComposerCreateDisplayEventConnection(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t connection_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool DisplayEventConnectionRequestVsyncChannel(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool DisplayEventConnectionSetEventRegistration(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool DisplayEventConnectionRequestNextVsync(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool DisplayEventConnectionGetVsyncTimeline(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool DisplayEventConnectionGetSchedulingPolicy(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool SurfaceComposerClientCreateLayer(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool SurfaceLayerInterfaceTokenOnly(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);

class BuiltinSurfaceComposer final : public AidlService<
    BuiltinSurfaceComposer, "android.gui.ISurfaceComposer"> {
public:
    static constexpr auto context_methods = std::tuple<
        context_method<3, &SurfaceComposerCreateClient>,
        context_method<2, &SurfaceComposerCreateDisplayEventConnection>>{};
};

class BuiltinDisplayEventConnection final : public AidlService<
    BuiltinDisplayEventConnection, "android.gui.IDisplayEventConnection"> {
public:
    static constexpr auto context_methods = std::tuple<
        context_method<1, &DisplayEventConnectionRequestVsyncChannel>,
        context_method<2, &DisplayEventConnectionSetEventRegistration>,
        context_method<3, &DisplayEventConnectionRequestNextVsync>,
        context_method<4, &DisplayEventConnectionGetVsyncTimeline>,
        context_method<5, &DisplayEventConnectionGetSchedulingPolicy>>{};
};

class BuiltinSurfaceComposerClient final : public AidlService<
    BuiltinSurfaceComposerClient, "android.gui.ISurfaceComposerClient"> {
public:
    static constexpr auto context_methods = std::tuple<
        context_method<1, &SurfaceComposerClientCreateLayer>>{};
};

class BuiltinSurfaceLayer final : public AidlService<
    BuiltinSurfaceLayer, "android.Layer.LayerHandle"> {
public:
    static constexpr auto context_methods = std::tuple<
        context_method<0, &SurfaceLayerInterfaceTokenOnly>>{};
};

} // namespace winand::ipc::binder
