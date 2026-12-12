#pragma once

#include "winand/desktop_state.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace winand::ipc::binder {

struct BuiltinReplyMetadata {
    uint64_t data_size{};
    uint64_t offsets_size{};
    uint64_t offsets_offset{};
    std::vector<std::byte> ancillary;
};

class BuiltinReplyContext {
public:
    virtual ~BuiltinReplyContext() = default;
    virtual uint32_t CreateDisplayEventConnection(uint32_t caller_pid) = 0;
    virtual bool CreateDisplayEventChannel(uint32_t caller_pid,
        uint32_t connection_handle, std::vector<std::byte>& parcel,
        BuiltinReplyMetadata& metadata) = 0;
    virtual bool RequestNextVsync(uint32_t caller_pid,
        uint32_t connection_handle) = 0;
    virtual bool CreateSurfaceComposerClient(uint32_t caller_pid,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) = 0;
    virtual bool CreateSurfaceComposerLayer(uint32_t caller_pid,
        uint32_t client_handle, std::string_view name,
        std::vector<std::byte>& parcel, BuiltinReplyMetadata& metadata) = 0;

    // Android desktop-windowing authority. Implementations own task state;
    // system APIs validate task existence rather than caller ownership.
    virtual std::optional<winand::ipc::DesktopTaskSnapshot> CreateDesktopTask(
        uint32_t caller_pid, const std::string& package_name,
        const std::string& activity_component) = 0;
    virtual bool FocusDesktopTask(uint32_t task_id) = 0;
    virtual bool CloseDesktopTask(uint32_t task_id) = 0;
    virtual bool ResizeDesktopTask(uint32_t task_id,
        winand::ipc::DesktopBounds bounds,
        winand::ipc::DesktopWindowingMode mode, int32_t resize_mode) = 0;
    virtual bool SetDesktopTaskResizable(uint32_t task_id,
        int32_t resizeable_mode) = 0;
    virtual std::vector<winand::ipc::DesktopTaskSnapshot> ListDesktopTasks(
        uint32_t display_id) = 0;
    virtual std::pair<uint32_t, uint32_t> DesktopDisplaySize(
        uint32_t display_id) = 0;
    virtual int32_t GetDesktopWindowingMode(uint32_t display_id) = 0;
    virtual bool SetDesktopWindowingMode(uint32_t display_id,
        int32_t windowing_mode) = 0;
    virtual std::optional<winand::ipc::DesktopTaskSnapshot>
        FindDesktopTaskForClient(uint32_t caller_pid) = 0;
};

} // namespace winand::ipc::binder
