#include "winand/binder/services/activity_task_manager.hpp"
#include "winand/binder/activity_launch.hpp"

#include "desktop_task_parcel.hpp"

#include <cstring>
#include <string>

namespace winand::ipc::binder {
namespace {

bool SkipNullableString8(ParcelReader& reader) {
    const auto length = reader.ReadI32();
    if (!length) return false;
    if (*length.value == -1) return true;
    if (*length.value < 0 || *length.value > 1'048'576) return false;
    const size_t byte_count = static_cast<size_t>(*length.value) + 1;
    if (byte_count > reader.Remaining() || !reader.Skip(byte_count)) return false;
    const size_t padding = (4 - (reader.offset() & 3)) & 3;
    return reader.Skip(padding);
}

bool ReadExplicitActivityLaunch(ParcelReader& reader,
                                std::u16string& package,
                                std::u16string& class_name) {
    // Kernel Binder preserves a stability metadata word after the strong
    // IApplicationThread object before the generated AIDL fields.
    if (!reader.Skip(sizeof(kernel::FlatBinderObject64)) || !reader.ReadU32()) return false;
    const auto calling_package = reader.ReadString16();
    const auto calling_feature = reader.ReadNullableString16();
    const auto intent_present = reader.ReadU32();
    if (!calling_package || !calling_feature || !intent_present ||
        *intent_present.value != 1 || !SkipNullableString8(reader)) return false;

    // Intent parcel order: action, typed Uri, type, identifier, flags,
    // extended flags, package, and nullable ComponentName strings.
    const auto uri_type = reader.ReadU32();
    if (!uri_type) return false;
    if (*uri_type.value == 1) {
        if (!SkipNullableString8(reader)) return false; // Uri.StringUri
    } else if (*uri_type.value != 0) {
        return false; // Opaque and hierarchical Uri encodings are not needed here.
    }
    if (!SkipNullableString8(reader) || !SkipNullableString8(reader)) return false;
    const auto flags = reader.ReadU32();
    const auto extended_flags = reader.ReadU32();
    if (!flags || !extended_flags || !SkipNullableString8(reader)) return false;

    const auto component_package = reader.ReadNullableString16();
    const auto component_class = reader.ReadNullableString16();
    if (!component_package || !component_class || !*component_package.value ||
        !*component_class.value || **component_package.value != *calling_package.value) return false;

    package.assign(*calling_package.value);
    class_name.assign(**component_class.value);
    if (class_name.empty()) return false;
    if (class_name.front() == u'.') {
        class_name.insert(0, package);
    } else if (class_name.find(u'.') == std::u16string::npos) {
        class_name.insert(0, package + u".");
    }
    return class_name.size() > package.size() &&
        class_name.compare(0, package.size(), package) == 0 &&
        class_name[package.size()] == u'.';
}

std::string ToUtf8(const std::u16string& value) {
    std::string result;
    result.reserve(value.size());
    for (const char16_t unit : value) {
        result.push_back(unit < 0x80 ? static_cast<char>(unit) : '?');
    }
    return result;
}

bool ReadInt32Args(ParcelReader& reader, int32_t& first) {
    const auto a = reader.ReadI32();
    if (!a) return false;
    first = *a.value;
    return true;
}

bool ReadInt32Args(ParcelReader& reader, int32_t& first, int32_t& second) {
    const auto a = reader.ReadI32();
    const auto b = reader.ReadI32();
    if (!a || !b) return false;
    first = *a.value;
    second = *b.value;
    return true;
}

bool ReadInt32Args(ParcelReader& reader, int32_t& first, int32_t& second,
                   int32_t& third) {
    const auto a = reader.ReadI32();
    const auto b = reader.ReadI32();
    const auto c = reader.ReadI32();
    if (!a || !b || !c) return false;
    first = *a.value;
    second = *b.value;
    third = *c.value;
    return true;
}

bool ReadInt32Args(ParcelReader& reader, int32_t& first, int32_t& second,
                   int32_t& third, int32_t& fourth) {
    const auto a = reader.ReadI32();
    const auto b = reader.ReadI32();
    const auto c = reader.ReadI32();
    const auto d = reader.ReadI32();
    if (!a || !b || !c || !d) return false;
    first = *a.value;
    second = *b.value;
    third = *c.value;
    fourth = *d.value;
    return true;
}

bool ReadBoundsArgs(ParcelReader& reader, winand::ipc::DesktopBounds& bounds) {
    const auto present = reader.ReadU32();
    if (!present || *present.value != 1) return false;
    const auto left = reader.ReadI32();
    const auto top = reader.ReadI32();
    const auto right = reader.ReadI32();
    const auto bottom = reader.ReadI32();
    if (!left || !top || !right || !bottom) return false;
    bounds = {*left.value, *top.value, *right.value, *bottom.value};
    return true;
}

void FinishReply(std::vector<std::byte>& result, BuiltinReplyMetadata& metadata,
                 const std::vector<uint64_t>& binder_offsets) {
    metadata.data_size = result.size();
    if (binder_offsets.empty()) {
        metadata.offsets_size = 0;
        metadata.offsets_offset = 0;
        return;
    }
    metadata.offsets_size = binder_offsets.size() * sizeof(uint64_t);
    while (result.size() % alignof(uint64_t)) result.push_back(std::byte{0});
    metadata.offsets_offset = result.size();
    for (const uint64_t offset : binder_offsets) {
        const auto* bytes = reinterpret_cast<const std::byte*>(&offset);
        result.insert(result.end(), bytes, bytes + sizeof(offset));
    }
}

void PatchParcelableSize(std::vector<std::byte>& bytes, size_t size_word_offset) {
    const uint32_t parcelable_size =
        static_cast<uint32_t>(bytes.size() - size_word_offset);
    std::memcpy(bytes.data() + size_word_offset, &parcelable_size, sizeof(parcelable_size));
}

void WriteTaskList(std::vector<std::byte>& result, ParcelWriter& writer,
                   const std::vector<winand::ipc::DesktopTaskSnapshot>& tasks,
                   bool root_infos, std::vector<uint64_t>& binder_offsets) {
    writer.WriteU32(static_cast<uint32_t>(tasks.size()));
    for (const auto& task : tasks) {
        writer.WriteU32(1); // Non-null RunningTaskInfo/RootTaskInfo element.
        const size_t size_word_offset = result.size();
        writer.WriteU32(0); // Generated structured-parcelable size, patched below.
        if (root_infos) {
            WriteRootTaskInfo(writer, task, binder_offsets);
        } else {
            WriteRunningTaskInfo(writer, task, binder_offsets);
        }
        PatchParcelableSize(result, size_word_offset);
    }
}

bool WriteActivityLaunchReply(ParcelReader& reader, std::vector<std::byte>& result,
                              uint64_t& data_size, uint64_t& offsets_size,
                              uint64_t& offsets_offset) {
    std::u16string package;
    std::u16string class_name;
    if (!ReadExplicitActivityLaunch(reader, package, class_name)) return false;

    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(0); // ActivityTaskManager.START_SUCCESS.
    const ActivityLaunchReplyHeader launch{
        activity_launch_reply_magic,
        activity_launch_reply_version,
        static_cast<uint32_t>(package.size()),
        static_cast<uint32_t>(class_name.size())};
    writer.WriteU32(launch.magic);
    writer.WriteU32(launch.version);
    writer.WriteU32(launch.package_units);
    writer.WriteU32(launch.class_units);
    writer.WriteString16(package);
    writer.WriteString16(class_name);
    data_size = result.size();
    offsets_size = 0;
    offsets_offset = 0;
    return true;
}

bool WriteActivityClientControllerReply(uint32_t controller_handle,
                                        std::vector<std::byte>& result,
                                        uint64_t& data_size, uint64_t& offsets_size,
                                        uint64_t& offsets_offset) {
    if (!controller_handle) return false;
    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    const auto object_offset = writer.WriteBinderHandle(controller_handle);
    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    writer.WriteU64(object_offset);
    return true;
}

} // namespace

bool ActivityTaskStartActivity(ParcelReader& reader, ParcelWriter& writer,
                               std::vector<std::byte>& result,
                               uint32_t related_handle, uint32_t caller_pid,
                               BuiltinReplyContext& context,
                               BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    static_cast<void>(related_handle);
    // Re-read the launch target to create the desktop task, then emit the
    // same launch reply the controller path produces.
    ParcelReader replay = reader;
    std::u16string package;
    std::u16string class_name;
    if (!ReadExplicitActivityLaunch(replay, package, class_name)) return false;
    const std::string package_name = ToUtf8(package);
    std::string component = package_name + "/";
    component += ToUtf8(class_name);
    if (!context.CreateDesktopTask(caller_pid, package_name, component)) return false;
    return WriteActivityLaunchReply(reader, result, metadata.data_size,
                                    metadata.offsets_size, metadata.offsets_offset);
}

bool ActivityTaskGetActivityClientController(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(writer);
    static_cast<void>(reader);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    return WriteActivityClientControllerReply(related_handle, result,
                                              metadata.data_size,
                                              metadata.offsets_size,
                                              metadata.offsets_offset);
}

bool ActivityTaskSetFocusedTask(ParcelReader& reader, ParcelWriter& writer,
                                std::vector<std::byte>& result,
                                uint32_t related_handle, uint32_t caller_pid,
                                BuiltinReplyContext& context,
                                BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t task_id = 0;
    if (!ReadInt32Args(reader, task_id) || task_id <= 0 ||
        !context.FocusDesktopTask(static_cast<uint32_t>(task_id))) {
        return false;
    }
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskMoveTaskToFront(ParcelReader& reader, ParcelWriter& writer,
                                 std::vector<std::byte>& result,
                                 uint32_t related_handle, uint32_t caller_pid,
                                 BuiltinReplyContext& context,
                                 BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    // FlatBinderObject64 + stability word, caller String16, then task/flags.
    // The trailing Bundle is not needed to focus the task and is ignored.
    if (!reader.Skip(sizeof(kernel::FlatBinderObject64)) || !reader.ReadU32() ||
        !reader.ReadString16()) {
        return false;
    }
    int32_t task_id = 0;
    int32_t flags = 0;
    if (!ReadInt32Args(reader, task_id, flags) || task_id <= 0) return false;
    static_cast<void>(flags);
    if (!context.FocusDesktopTask(static_cast<uint32_t>(task_id))) return false;
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskRemoveTask(ParcelReader& reader, ParcelWriter& writer,
                            std::vector<std::byte>& result,
                            uint32_t related_handle, uint32_t caller_pid,
                            BuiltinReplyContext& context,
                            BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t task_id = 0;
    if (!ReadInt32Args(reader, task_id)) return false;
    const bool removed = task_id > 0 &&
        context.CloseDesktopTask(static_cast<uint32_t>(task_id));
    writer.WriteU32(0);
    writer.WriteU32(removed ? 1 : 0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskGetTasks(ParcelReader& reader, ParcelWriter& writer,
                          std::vector<std::byte>& result,
                          uint32_t related_handle, uint32_t caller_pid,
                          BuiltinReplyContext& context,
                          BuiltinReplyMetadata& metadata) {
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t max_num = 0;
    int32_t filter_only_visible = 0;
    int32_t keep_intent_extra = 0;
    int32_t display_id = 0;
    if (!ReadInt32Args(reader, max_num, filter_only_visible, keep_intent_extra,
                       display_id)) {
        return false;
    }
    static_cast<void>(keep_intent_extra);
    if (max_num < 0 || display_id < -1) return false;
    // Display.INVALID_DISPLAY (-1) means "all displays".
    const uint32_t filter_display = display_id < 0
        ? static_cast<uint32_t>(-1)
        : static_cast<uint32_t>(display_id);
    auto tasks = context.ListDesktopTasks(filter_display);
    if (filter_only_visible) {
        std::vector<winand::ipc::DesktopTaskSnapshot> visible;
        for (const auto& task : tasks) {
            if (task.visible) visible.push_back(task);
        }
        tasks = std::move(visible);
    }
    if (max_num > 0 && static_cast<int32_t>(tasks.size()) > max_num) {
        tasks.resize(static_cast<size_t>(max_num));
    }
    writer.WriteU32(0);
    std::vector<uint64_t> binder_offsets;
    WriteTaskList(result, writer, tasks, false, binder_offsets);
    FinishReply(result, metadata, binder_offsets);
    return true;
}

bool ActivityTaskSetTaskResizeable(ParcelReader& reader, ParcelWriter& writer,
                                   std::vector<std::byte>& result,
                                   uint32_t related_handle, uint32_t caller_pid,
                                   BuiltinReplyContext& context,
                                   BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t task_id = 0;
    int32_t resizeable_mode = 0;
    if (!ReadInt32Args(reader, task_id, resizeable_mode) || task_id <= 0 ||
        !context.SetDesktopTaskResizable(static_cast<uint32_t>(task_id),
                                         resizeable_mode)) {
        return false;
    }
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskResizeTask(ParcelReader& reader, ParcelWriter& writer,
                            std::vector<std::byte>& result,
                            uint32_t related_handle, uint32_t caller_pid,
                            BuiltinReplyContext& context,
                            BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t task_id = 0;
    if (!ReadInt32Args(reader, task_id) || task_id <= 0) return false;
    winand::ipc::DesktopBounds bounds{};
    if (!ReadBoundsArgs(reader, bounds)) return false;
    int32_t resize_mode = 0;
    if (!ReadInt32Args(reader, resize_mode)) return false;
    if (!context.ResizeDesktopTask(static_cast<uint32_t>(task_id), bounds,
                                   winand::ipc::DesktopWindowingMode::Freeform,
                                   resize_mode)) {
        return false;
    }
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskMoveRootTaskToDisplay(ParcelReader& reader, ParcelWriter& writer,
                                       std::vector<std::byte>& result,
                                       uint32_t related_handle, uint32_t caller_pid,
                                       BuiltinReplyContext& context,
                                       BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    int32_t task_id = 0;
    int32_t display_id = 0;
    if (!ReadInt32Args(reader, task_id, display_id) || task_id <= 0 ||
        display_id != 0) {
        return false;
    }
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskMoveRootTaskToDisplayOnTopOrBottom(
    ParcelReader& reader, ParcelWriter& writer, std::vector<std::byte>& result,
    uint32_t related_handle, uint32_t caller_pid,
    BuiltinReplyContext& context, BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    static_cast<void>(context);
    int32_t task_id = 0;
    int32_t display_id = 0;
    if (!ReadInt32Args(reader, task_id, display_id) || task_id <= 0 ||
        display_id != 0) {
        return false;
    }
    const auto on_top = reader.ReadI32();
    if (!on_top) return false;
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskMoveTaskToRootTask(ParcelReader& reader, ParcelWriter& writer,
                                    std::vector<std::byte>& result,
                                    uint32_t related_handle, uint32_t caller_pid,
                                    BuiltinReplyContext& context,
                                    BuiltinReplyMetadata& metadata) {
    static_cast<void>(result);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    int32_t task_id = 0;
    int32_t root_task_id = 0;
    int32_t move_on_top = 0;
    if (!ReadInt32Args(reader, task_id, root_task_id, move_on_top) || task_id <= 0 ||
        root_task_id <= 0) {
        return false;
    }
    static_cast<void>(move_on_top);
    if (!context.FocusDesktopTask(static_cast<uint32_t>(task_id))) return false;
    writer.WriteU32(0);
    metadata.data_size = result.size();
    return true;
}

bool ActivityTaskGetAllRootTaskInfos(ParcelReader& reader, ParcelWriter& writer,
                                     std::vector<std::byte>& result,
                                     uint32_t related_handle, uint32_t caller_pid,
                                     BuiltinReplyContext& context,
                                     BuiltinReplyMetadata& metadata) {
    static_cast<void>(reader);
    static_cast<void>(related_handle);
    static_cast<void>(caller_pid);
    const auto tasks = context.ListDesktopTasks(0);
    writer.WriteU32(0);
    std::vector<uint64_t> binder_offsets;
    WriteTaskList(result, writer, tasks, true, binder_offsets);
    FinishReply(result, metadata, binder_offsets);
    return true;
}

bool BuiltinActivityTaskManager::ReplyWithController(
    uint32_t code, std::span<const std::byte> parcel, uint32_t controller_handle,
    std::vector<std::byte>& result, uint64_t& data_size, uint64_t& offsets_size,
    uint64_t& offsets_offset) {
    // Android 17's IActivityTaskManager transaction table assigns code 1 to
    // startActivity. Do not treat code 2 (startActivities) as a single Intent.
    result.clear();
    data_size = 0;
    offsets_size = 0;
    offsets_offset = 0;
    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.app.IActivityTaskManager">())
        return false;

    if (code == 1) {
        return WriteActivityLaunchReply(reader, result, data_size, offsets_size,
                                        offsets_offset);
    }
    if (code != 16) return Base::Reply(code, parcel, result);

    return WriteActivityClientControllerReply(controller_handle, result, data_size,
                                              offsets_size, offsets_offset);
}

} // namespace winand::ipc::binder
