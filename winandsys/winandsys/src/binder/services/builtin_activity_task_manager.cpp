#include "winand/binder/services/activity_task_manager.hpp"
#include "winand/binder/activity_launch.hpp"

#include <string>

namespace winand::ipc::binder {
namespace {

void append_u64(std::vector<std::byte>& destination, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(value));
}

bool SkipNullableString8(ParcelReader& reader) {
    const auto length = reader.ReadI32();
    if (!length) return false;
    if (*length.value == -1) return true;
    if (*length.value < 0 || *length.value > 1'048'576) return false;
    const auto byte_count = static_cast<size_t>(*length.value) + 1;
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
        !*component_class.value ||
        **component_package.value != *calling_package.value) return false;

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

} // namespace

bool BuiltinActivityTaskManager::ReplyWithController(
    uint32_t code, std::span<const std::byte> parcel, uint32_t controller_handle,
    std::vector<std::byte>& result, uint64_t& data_size, uint64_t& offsets_size,
    uint64_t& offsets_offset) {
    // Android 17's IActivityTaskManager transaction table assigns code 1 to
    // startActivity. Do not treat code 2 (startActivities) as a single Intent.
    if (code == 1) {
        ParcelReader reader(parcel);
        std::u16string package;
        std::u16string class_name;
        if (!reader.template VerifyInterfaceToken<"android.app.IActivityTaskManager">() ||
            !ReadExplicitActivityLaunch(reader, package, class_name)) return false;

        result.clear();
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
    if (code != 16) return Base::Reply(code, parcel, result);

    result.clear();
    ParcelReader reader(parcel);
    if (!reader.template VerifyInterfaceToken<"android.app.IActivityTaskManager">() ||
        !controller_handle) return false;

    ParcelWriter writer(result);
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(UINT32_C(0x73682a85)); // BINDER_TYPE_HANDLE.
    writer.WriteU32(0); // Binder flags.
    writer.WriteU64(controller_handle);
    writer.WriteU64(0); // Cookie is unused for a handle object.
    writer.WriteU32(12); // SYSTEM Binder stability.
    data_size = result.size();
    offsets_size = sizeof(uint64_t);
    offsets_offset = result.size();
    append_u64(result, sizeof(uint32_t));
    return true;
}

} // namespace winand::ipc::binder
