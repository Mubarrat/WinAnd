#pragma once

#include "winand/binder/aidl_service.hpp"
#include "winand/binder/builtin_reply_context.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

class BuiltinWindowManager;

bool WindowManagerGetInitialDisplaySize(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowManagerGetWindowingMode(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowManagerSetWindowingMode(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowManagerIsEligibleForDesktopMode(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowManagerGetPossibleDisplayInfo(ParcelReader& reader,
    ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowManagerOpenSession(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
class BuiltinWindowManager final
    : public AidlService<BuiltinWindowManager, "android.view.IWindowManager"> {
public:
    static void HideTransientBars(int32_t display_id);
    static void SetRecentsVisibility(bool visible);
    static bool HasNavigationBar(int32_t display_id);

    static constexpr auto methods = std::tuple<
        oneway<67, &BuiltinWindowManager::HideTransientBars>,
        oneway<68, &BuiltinWindowManager::SetRecentsVisibility>,
        method<71, &BuiltinWindowManager::HasNavigationBar>>{};

    static bool ReplyWithController(uint32_t code, std::span<const std::byte> parcel,
                                    uint32_t session_handle,
                                    std::vector<std::byte>& result,
                                    uint64_t& data_size, uint64_t& offsets_size,
                                    uint64_t& offsets_offset);

    static constexpr auto context_methods = std::tuple<
        context_method<5, &WindowManagerGetInitialDisplaySize>,
        context_method<6, &WindowManagerGetInitialDisplaySize>,
        context_method<96, &WindowManagerGetWindowingMode>,
        context_method<97, &WindowManagerSetWindowingMode>,
        context_method<103, &WindowManagerIsEligibleForDesktopMode>,
        context_method<115, &WindowManagerGetPossibleDisplayInfo>,
        context_method<4, &WindowManagerOpenSession>>{};
};

class BuiltinWindowSession;

bool WindowSessionStartMovingTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowSessionFinishMovingTask(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowSessionAddToDisplayAsUser(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);
bool WindowSessionRelayout(ParcelReader& reader, ParcelWriter& writer,
    std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata);

class BuiltinWindowSession final : public AidlService<
    BuiltinWindowSession, "android.view.IWindowSession"> {
    using Base = AidlService<BuiltinWindowSession, "android.view.IWindowSession">;

public:
    static bool RemoveWindow(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool RelayoutAsyncNoOp(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool WindowBinderNoOp(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool GenerateDisplayHash(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool SetOnBackInvokedCallbackInfo(ParcelReader& reader,
        ParcelWriter& writer, std::vector<uint64_t>& binder_offsets);
    static bool PrepareFrame(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool ScreenAddToDisplayAsUser(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool ScreenRelayout(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<2, &BuiltinWindowSession::ScreenAddToDisplayAsUser>,
        raw_method<3, &BuiltinWindowSession::RemoveWindow>,
        raw_method<4, &BuiltinWindowSession::ScreenRelayout>,
        raw_method<5, &BuiltinWindowSession::RelayoutAsyncNoOp>,
        raw_method<6, &BuiltinWindowSession::WindowBinderNoOp>,
        raw_method<7, &BuiltinWindowSession::WindowBinderNoOp>,
        raw_method<9, &BuiltinWindowSession::WindowBinderNoOp>,
        raw_method<10, &BuiltinWindowSession::WindowBinderNoOp>,
        raw_method<37, &BuiltinWindowSession::GenerateDisplayHash>,
        raw_method<38, &BuiltinWindowSession::SetOnBackInvokedCallbackInfo>,
        raw_method<8, &BuiltinWindowSession::PrepareFrame>>{};

    static constexpr auto context_methods = std::tuple<
        context_method<24, &WindowSessionStartMovingTask>,
        context_method<25, &WindowSessionFinishMovingTask>>{};

    static bool ReplyWithContext(uint32_t code, std::span<const std::byte> parcel,
        std::vector<std::byte>& result, uint32_t related_handle,
        uint32_t caller_pid, BuiltinReplyContext& context,
        BuiltinReplyMetadata& metadata);
};

} // namespace winand::ipc::binder
