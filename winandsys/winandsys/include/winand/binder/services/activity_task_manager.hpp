#pragma once

#include "winand/binder/aidl_service.hpp"
#include "winand/binder/builtin_reply_context.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

class BuiltinActivityTaskManager;

bool ActivityTaskStartActivity(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskGetActivityClientController(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskSetFocusedTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskMoveTaskToFront(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskRemoveTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskGetTasks(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskSetTaskResizeable(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskResizeTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskMoveRootTaskToDisplay(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskMoveRootTaskToDisplayOnTopOrBottom(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskMoveTaskToRootTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool ActivityTaskGetAllRootTaskInfos(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);

class BuiltinActivityTaskManager final : public AidlService<
    BuiltinActivityTaskManager, "android.app.IActivityTaskManager"> {
    using Base = AidlService<BuiltinActivityTaskManager,
                             "android.app.IActivityTaskManager">;

public:
    static bool ReplyWithController(uint32_t code, std::span<const std::byte> parcel,
                                    uint32_t controller_handle,
                                    std::vector<std::byte>& result,
                                    uint64_t& data_size, uint64_t& offsets_size,
                                    uint64_t& offsets_offset);

    static constexpr auto context_methods = std::tuple<
        context_method<1, &ActivityTaskStartActivity>,
        context_method<16, &ActivityTaskGetActivityClientController>,
        context_method<19, &ActivityTaskSetFocusedTask>,
        context_method<25, &ActivityTaskMoveTaskToFront>,
        context_method<22, &ActivityTaskRemoveTask>,
        context_method<24, &ActivityTaskGetTasks>,
        context_method<48, &ActivityTaskSetTaskResizeable>,
        context_method<49, &ActivityTaskResizeTask>,
        context_method<50, &ActivityTaskMoveRootTaskToDisplay>,
        context_method<99, &ActivityTaskMoveRootTaskToDisplayOnTopOrBottom>,
        context_method<51, &ActivityTaskMoveTaskToRootTask>,
        context_method<54, &ActivityTaskGetAllRootTaskInfos>>{};
};

} // namespace winand::ipc::binder
