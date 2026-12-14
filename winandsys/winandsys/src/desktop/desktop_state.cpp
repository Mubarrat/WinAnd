#include "winand/desktop_state.hpp"

#include <algorithm>
#include <limits>
#include <string_view>

namespace winand::ipc {
namespace {

constexpr int64_t max_coordinate = 32'768;
constexpr int64_t max_dimension = 16'384;
constexpr size_t max_identity_length = 512;

bool valid_identity(std::string_view value) {
    return !value.empty() && value.size() <= max_identity_length &&
        value.find('\0') == std::string_view::npos;
}

bool valid_mode(DesktopWindowingMode mode) {
    return mode == DesktopWindowingMode::Fullscreen ||
        mode == DesktopWindowingMode::Freeform;
}

bool valid_launch_mode(DesktopLaunchMode mode) {
    return mode == DesktopLaunchMode::Standard ||
        mode == DesktopLaunchMode::SingleTask ||
        mode == DesktopLaunchMode::SingleInstance;
}

bool valid_bounds(DesktopBounds bounds) {
    const int64_t left = bounds.left;
    const int64_t top = bounds.top;
    const int64_t right = bounds.right;
    const int64_t bottom = bounds.bottom;
    const int64_t width = right - left;
    const int64_t height = bottom - top;
    return left >= -max_coordinate && top >= -max_coordinate &&
        right <= max_coordinate && bottom <= max_coordinate &&
        width > 0 && width <= max_dimension &&
        height > 0 && height <= max_dimension;
}

bool valid_spec(const DesktopTaskSpec& spec) {
    return spec.client_id != 0 && spec.display_id == 0 &&
        valid_identity(spec.package_name) && valid_identity(spec.task_affinity) &&
        valid_identity(spec.activity_component) && valid_launch_mode(spec.launch_mode) &&
        valid_mode(spec.windowing_mode) && valid_bounds(spec.bounds);
}

} // namespace

std::optional<DesktopTaskSnapshot> DesktopState::CreateTask(
    const DesktopTaskSpec& spec) {
    if (!valid_spec(spec)) return std::nullopt;

    std::lock_guard lock(mutex_);
    const bool launch_mode_reuses_task = spec.launch_mode != DesktopLaunchMode::Standard;
    auto reusable = tasks_.end();
    for (auto iterator = tasks_.begin(); iterator != tasks_.end(); ++iterator) {
        const auto& task = iterator->second;
        if (task.display_id != spec.display_id || task.user_id != spec.user_id ||
            task.package_name != spec.package_name) continue;

        const bool multiple_instances_disabled =
            !spec.supports_multiple_instances || !task.supports_multiple_instances;
        const bool same_launch_component =
            std::find(task.activity_stack.begin(), task.activity_stack.end(),
                spec.activity_component) != task.activity_stack.end();
        if (multiple_instances_disabled ||
            (launch_mode_reuses_task && same_launch_component)) {
            reusable = iterator;
            break;
        }
    }

    if (reusable != tasks_.end()) {
        if (next_z_order_ == std::numeric_limits<uint64_t>::max()) return std::nullopt;
        if (reusable->second.generation == std::numeric_limits<uint64_t>::max())
            return std::nullopt;
        for (auto& [id, task] : tasks_) {
            static_cast<void>(id);
            if (task.focused && task.task_id != reusable->second.task_id &&
                task.display_id == reusable->second.display_id &&
                task.generation == std::numeric_limits<uint64_t>::max()) return std::nullopt;
        }
        for (auto& [id, task] : tasks_) {
            static_cast<void>(id);
            if (task.focused && task.task_id != reusable->second.task_id &&
                task.display_id == reusable->second.display_id) {
                task.focused = false;
                ++task.generation;
            }
        }
        auto& task = reusable->second;
        task.visible = true;
        task.focused = true;
        task.z_order = next_z_order_++;
        ++task.generation;
        return task;
    }

    if (next_task_id_ == std::numeric_limits<uint64_t>::max() ||
        next_z_order_ == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    for (auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (task.focused && task.display_id == spec.display_id &&
            task.generation == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    }
    for (auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (task.focused && task.display_id == spec.display_id) {
            task.focused = false;
            ++task.generation;
        }
    }

    DesktopTaskSnapshot task{};
    task.task_id = next_task_id_++;
    task.client_id = spec.client_id;
    task.display_id = spec.display_id;
    task.user_id = spec.user_id;
    task.package_name = spec.package_name;
    task.task_affinity = spec.task_affinity;
    task.activity_stack.push_back(spec.activity_component);
    task.launch_mode = spec.launch_mode;
    task.supports_multiple_instances = spec.supports_multiple_instances;
    task.windowing_mode = spec.windowing_mode;
    task.bounds = spec.bounds;
    task.z_order = next_z_order_++;
    task.focused = true;
    task.visible = true;
    task.generation = 1;
    tasks_.emplace(task.task_id, task);
    return task;
}

bool DesktopState::UpdateWindow(uint64_t task_id, uint64_t expected_generation,
    DesktopWindowingMode mode, DesktopBounds bounds) {
    if (!valid_mode(mode) || !valid_bounds(bounds)) return false;
    std::lock_guard lock(mutex_);
    const auto found = tasks_.find(task_id);
    if (found == tasks_.end() || found->second.generation != expected_generation ||
        found->second.generation == std::numeric_limits<uint64_t>::max()) return false;
    found->second.windowing_mode = mode;
    found->second.bounds = bounds;
    ++found->second.generation;
    return true;
}

bool DesktopState::SetFocusedTask(uint64_t task_id, uint64_t expected_generation) {
    std::lock_guard lock(mutex_);
    const auto found = tasks_.find(task_id);
    if (found == tasks_.end() || found->second.generation != expected_generation ||
        found->second.generation == std::numeric_limits<uint64_t>::max() ||
        next_z_order_ == std::numeric_limits<uint64_t>::max()) return false;
    for (auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (task.focused && task.task_id != task_id) {
            if (task.display_id == found->second.display_id &&
                task.generation == std::numeric_limits<uint64_t>::max()) return false;
        }
    }
    for (auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (task.focused && task.task_id != task_id &&
            task.display_id == found->second.display_id) {
            task.focused = false;
            ++task.generation;
        }
    }
    found->second.focused = true;
    found->second.visible = true;
    found->second.z_order = next_z_order_++;
    ++found->second.generation;
    return true;
}

bool DesktopState::SetVisible(uint64_t task_id, uint64_t expected_generation,
    bool visible) {
    std::lock_guard lock(mutex_);
    const auto found = tasks_.find(task_id);
    if (found == tasks_.end() || found->second.generation != expected_generation ||
        found->second.generation == std::numeric_limits<uint64_t>::max()) return false;
    if (found->second.visible == visible) return true;
    if (!visible && found->second.focused) {
        for (const auto& [id, task] : tasks_) {
            static_cast<void>(id);
            if (task.visible && !task.focused &&
                task.generation == std::numeric_limits<uint64_t>::max()) return false;
        }
    }

    found->second.visible = visible;
    found->second.focused = false;
    ++found->second.generation;
    if (!visible) {
        auto next = tasks_.end();
        for (auto iterator = tasks_.begin(); iterator != tasks_.end(); ++iterator) {
            const auto& task = iterator->second;
            if (task.visible && (next == tasks_.end() ||
                task.z_order > next->second.z_order)) next = iterator;
        }
        if (next != tasks_.end() && next->second.generation !=
            std::numeric_limits<uint64_t>::max()) {
            next->second.focused = true;
            ++next->second.generation;
        }
    }
    return true;
}

bool DesktopState::RemoveTask(uint64_t task_id, uint64_t expected_generation) {
    std::lock_guard lock(mutex_);
    const auto found = tasks_.find(task_id);
    if (found == tasks_.end() || found->second.generation != expected_generation) return false;
    const bool was_focused = found->second.focused;
    tasks_.erase(found);
    if (was_focused) {
        auto next = tasks_.end();
        for (auto iterator = tasks_.begin(); iterator != tasks_.end(); ++iterator) {
            const auto& task = iterator->second;
            if (task.visible && (next == tasks_.end() ||
                task.z_order > next->second.z_order)) next = iterator;
        }
        if (next != tasks_.end() && next->second.generation !=
            std::numeric_limits<uint64_t>::max()) {
            next->second.focused = true;
            ++next->second.generation;
        }
    }
    return true;
}

void DesktopState::RemoveClient(uint32_t client_id) {
    if (!client_id) return;
    std::lock_guard lock(mutex_);
    bool removed_focused = false;
    for (auto iterator = tasks_.begin(); iterator != tasks_.end();) {
        if (iterator->second.client_id == client_id) {
            removed_focused = removed_focused || iterator->second.focused;
            iterator = tasks_.erase(iterator);
        } else {
            ++iterator;
        }
    }
    if (removed_focused) {
        auto next = tasks_.end();
        for (auto iterator = tasks_.begin(); iterator != tasks_.end(); ++iterator) {
            const auto& task = iterator->second;
            if (task.visible && (next == tasks_.end() ||
                task.z_order > next->second.z_order)) next = iterator;
        }
        if (next != tasks_.end() && next->second.generation !=
            std::numeric_limits<uint64_t>::max()) {
            next->second.focused = true;
            ++next->second.generation;
        }
    }
}

std::optional<DesktopTaskSnapshot> DesktopState::FindTaskForPackage(
    const std::string& package_name, uint32_t user_id, uint32_t display_id) const {
    if (!valid_identity(package_name)) return std::nullopt;
    std::lock_guard lock(mutex_);
    std::optional<DesktopTaskSnapshot> newest;
    for (const auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (task.display_id != display_id || task.user_id != user_id ||
            task.package_name != package_name) continue;
        if (!newest || task.z_order > newest->z_order) newest = task;
    }
    return newest;
}

std::optional<DesktopTaskSnapshot> DesktopState::FindTask(uint64_t task_id) const {
    std::lock_guard lock(mutex_);
    const auto found = tasks_.find(task_id);
    return found == tasks_.end() ? std::nullopt :
        std::optional<DesktopTaskSnapshot>{found->second};
}

std::vector<DesktopTaskSnapshot> DesktopState::Snapshot(
    std::optional<uint32_t> display_id) const {
    std::lock_guard lock(mutex_);
    std::vector<DesktopTaskSnapshot> result;
    result.reserve(tasks_.size());
    for (const auto& [id, task] : tasks_) {
        static_cast<void>(id);
        if (!display_id || task.display_id == *display_id) result.push_back(task);
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        if (left.z_order != right.z_order) return left.z_order < right.z_order;
        return left.task_id < right.task_id;
    });
    return result;
}

} // namespace winand::ipc
