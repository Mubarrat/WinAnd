#pragma once

#include <cstdint>

namespace winand::ipc::binder {

inline constexpr uint32_t activity_launch_reply_magic = UINT32_C(0x54434157);
inline constexpr uint32_t activity_launch_reply_version = 1;

struct ActivityLaunchReplyHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t package_units;
    uint32_t class_units;
};

static_assert(sizeof(ActivityLaunchReplyHeader) == 16);

} // namespace winand::ipc::binder
