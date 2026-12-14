#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace winand::ipc {

enum class DesktopLaunchMode : uint8_t {
    Standard,
    SingleTask,
    SingleInstance,
};

enum class DesktopWindowingMode : uint8_t {
    Fullscreen,
    Freeform,
};

struct DesktopBounds {
    int32_t left{};
    int32_t top{};
    int32_t right{};
    int32_t bottom{};
    friend bool operator==(const DesktopBounds&, const DesktopBounds&) = default;
};

struct DesktopTaskSpec {
    uint32_t client_id{};
    uint32_t display_id{};
    uint32_t user_id{};
    std::string package_name;
    std::string task_affinity;
    std::string activity_component;
    DesktopLaunchMode launch_mode = DesktopLaunchMode::Standard;
    bool supports_multiple_instances = true;
    DesktopWindowingMode windowing_mode = DesktopWindowingMode::Fullscreen;
    DesktopBounds bounds{0, 0, 1024, 768};
};

struct DesktopTaskSnapshot {
    uint64_t task_id{};
    uint32_t client_id{};
    uint32_t display_id{};
    uint32_t user_id{};
    std::string package_name;
    std::string task_affinity;
    std::vector<std::string> activity_stack;
    DesktopLaunchMode launch_mode = DesktopLaunchMode::Standard;
    bool supports_multiple_instances = true;
    DesktopWindowingMode windowing_mode = DesktopWindowingMode::Fullscreen;
    DesktopBounds bounds{};
    uint64_t z_order{};
    bool focused{};
    bool visible{};
    uint64_t generation{};
};

class DesktopState {
public:
    std::optional<DesktopTaskSnapshot> CreateTask(const DesktopTaskSpec& spec);
    bool UpdateWindow(uint64_t task_id, uint64_t expected_generation,
                      DesktopWindowingMode mode, DesktopBounds bounds);
    bool SetFocusedTask(uint64_t task_id, uint64_t expected_generation);
    bool SetVisible(uint64_t task_id, uint64_t expected_generation, bool visible);
    bool RemoveTask(uint64_t task_id, uint64_t expected_generation);
    void RemoveClient(uint32_t client_id);
    std::optional<DesktopTaskSnapshot> FindTask(uint64_t task_id) const;
    // Newest (highest z-order) task for a package, if one is running.
    std::optional<DesktopTaskSnapshot> FindTaskForPackage(
        const std::string& package_name, uint32_t user_id, uint32_t display_id) const;
    std::vector<DesktopTaskSnapshot> Snapshot(
        std::optional<uint32_t> display_id = std::nullopt) const;

private:
    mutable std::mutex mutex_;
    std::map<uint64_t, DesktopTaskSnapshot> tasks_;
    uint64_t next_task_id_ = 1;
    uint64_t next_z_order_ = 1;
};

} // namespace winand::ipc
