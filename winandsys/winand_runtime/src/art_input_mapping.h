#pragma once

#include <windows.h>

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace winand::runtime {

constexpr int AndroidMetaState(std::uint32_t flags) noexcept {
    return static_cast<int>((flags >> 25) & 3) |
        ((flags & (1u << 27)) ? 0x1000 : 0) |
        ((flags & (1u << 28)) ? 0x10000 : 0);
}

constexpr int AndroidKeyCode(int virtual_key) noexcept {
    if (virtual_key >= 'A' && virtual_key <= 'Z') return 29 + virtual_key - 'A';
    if (virtual_key >= '0' && virtual_key <= '9') return 7 + virtual_key - '0';
    switch (virtual_key) {
    case VK_BROWSER_BACK: return 4;
    case VK_BACK: return 67;
    case VK_TAB: return 61;
    case VK_RETURN: return 66;
    case VK_ESCAPE: return 111;
    case VK_SPACE: return 62;
    case VK_PRIOR: return 92;
    case VK_NEXT: return 93;
    case VK_END: return 123;
    case VK_HOME: return 122;
    case VK_LEFT: return 21;
    case VK_UP: return 19;
    case VK_RIGHT: return 22;
    case VK_DOWN: return 20;
    case VK_INSERT: return 124;
    case VK_DELETE: return 112;
    case VK_SHIFT: return 59;
    case VK_CONTROL: return 113;
    case VK_MENU: return 57;
    case VK_LSHIFT: return 59;
    case VK_RSHIFT: return 60;
    case VK_LCONTROL: return 113;
    case VK_RCONTROL: return 114;
    case VK_LMENU: return 57;
    case VK_RMENU: return 58;
    case VK_LWIN: return 117;
    case VK_RWIN: return 118;
    case VK_CAPITAL: return 115;
    case VK_NUMLOCK: return 143;
    case VK_APPS: return 82;
    case VK_NUMPAD0: return 144;
    case VK_NUMPAD1: return 145;
    case VK_NUMPAD2: return 146;
    case VK_NUMPAD3: return 147;
    case VK_NUMPAD4: return 148;
    case VK_NUMPAD5: return 149;
    case VK_NUMPAD6: return 150;
    case VK_NUMPAD7: return 151;
    case VK_NUMPAD8: return 152;
    case VK_NUMPAD9: return 153;
    case VK_MULTIPLY: return 155;
    case VK_ADD: return 157;
    case VK_SEPARATOR: return 159;
    case VK_SUBTRACT: return 156;
    case VK_DECIMAL: return 158;
    case VK_DIVIDE: return 154;
    case VK_OEM_1: return 74;
    case VK_OEM_PLUS: return 70;
    case VK_OEM_COMMA: return 55;
    case VK_OEM_MINUS: return 69;
    case VK_OEM_PERIOD: return 56;
    case VK_OEM_2: return 76;
    case VK_OEM_3: return 68;
    case VK_OEM_4: return 71;
    case VK_OEM_5: return 73;
    case VK_OEM_6: return 72;
    case VK_OEM_7: return 75;
    case VK_OEM_102: return 73;
    case VK_F1: return 131;
    case VK_F2: return 132;
    case VK_F3: return 133;
    case VK_F4: return 134;
    case VK_F5: return 135;
    case VK_F6: return 136;
    case VK_F7: return 137;
    case VK_F8: return 138;
    case VK_F9: return 139;
    case VK_F10: return 140;
    case VK_F11: return 141;
    case VK_F12: return 142;
    default: return 0;
    }
}

constexpr bool IsTextProducingKey(int virtual_key) noexcept {
    if ((virtual_key >= 'A' && virtual_key <= 'Z') ||
        (virtual_key >= '0' && virtual_key <= '9') ||
        (virtual_key >= VK_NUMPAD0 && virtual_key <= VK_NUMPAD9))
        return true;
    switch (virtual_key) {
    case VK_SPACE:
    case VK_MULTIPLY:
    case VK_ADD:
    case VK_SEPARATOR:
    case VK_SUBTRACT:
    case VK_DECIMAL:
    case VK_DIVIDE:
    case VK_OEM_1:
    case VK_OEM_PLUS:
    case VK_OEM_COMMA:
    case VK_OEM_MINUS:
    case VK_OEM_PERIOD:
    case VK_OEM_2:
    case VK_OEM_3:
    case VK_OEM_4:
    case VK_OEM_5:
    case VK_OEM_6:
    case VK_OEM_7:
    case VK_OEM_102:
        return true;
    default:
        return false;
    }
}

struct AndroidKeyTiming {
    std::uint64_t down_time{};
    int repeat_count{};
};

struct TextChunk {
    std::array<std::uint16_t, 2> units{};
    std::size_t size = 0;
};

struct MousePointerEvent {
    int action = 7; // MotionEvent.ACTION_HOVER_MOVE.
    bool generic = true;
    int button_state = 0;
    std::uint64_t down_time = 0;
    bool dispatch = true;
    int action_button = 0;
};

constexpr int AndroidPointerSource(const MousePointerEvent& event) noexcept {
    return event.generic ? 0x00002002 : 0x00001002; // MOUSE / TOUCHSCREEN.
}

constexpr int AndroidPointerToolType(const MousePointerEvent& event) noexcept {
    return event.generic ? 3 : 1; // MOUSE / FINGER.
}

constexpr int AndroidWheelAxis(bool horizontal) noexcept {
    return horizontal ? 10 : 9; // AXIS_HSCROLL / AXIS_VSCROLL.
}

constexpr float AndroidWheelDistance(int windows_delta) noexcept {
    return static_cast<float>(windows_delta) / 120.0f;
}

// A pointer-up event still contains the departing contact. Compact the
// active list only after copying the snapshot used to construct MotionEvent.
struct TouchFrame {
    struct Contact { int windows_id, id, x, y; };
    std::array<Contact, 16> contacts{};
    int count = 0;
    int action = 0;
    std::uint64_t down_time = 0;
};

class TouchState final {
public:
    enum class Change { Down, Move, Up, Cancel };

    TouchFrame Update(Change change, int windows_id, int x, int y, std::uint64_t now) noexcept {
        int index = 0;
        unsigned used = 0;
        while (index < active_.count && active_.contacts[index].windows_id != windows_id) {
            used |= 1u << active_.contacts[index].id;
            ++index;
        }
        if (change == Change::Down) {
            if (index != active_.count || index == static_cast<int>(active_.contacts.size())) return {};
            int id = 0;
            while (used & (1u << id)) ++id;
            if (!index) active_.down_time = now;
            active_.contacts[index] = {windows_id, id, x, y};
            ++active_.count;
            active_.action = index ? 5 | (index << 8) : 0;
            return active_;
        }
        if (index == active_.count) return {};
        if (change == Change::Cancel) {
            active_.action = 3;
            const auto frame = active_;
            active_.count = 0;
            return frame;
        }
        active_.contacts[index].x = x;
        active_.contacts[index].y = y;
        if (change == Change::Move) {
            active_.action = 2;
            return active_;
        }
        active_.action = active_.count == 1 ? 1 : 6 | (index << 8);
        const auto frame = active_;
        --active_.count;
        for (; index < active_.count; ++index) active_.contacts[index] = active_.contacts[index + 1];
        return frame;
    }

private:
    TouchFrame active_;
};

class MousePointerState final {
public:
    MousePointerEvent Move(std::uint64_t) noexcept {
        if (down_) return {2, false, buttons(), down_time_, true}; // ACTION_MOVE.
        if (!hovering_) {
            hovering_ = true;
            return {9, true, buttons_, 0, true}; // ACTION_HOVER_ENTER has no down time.
        }
        return {7, true, buttons_, 0, true}; // ACTION_HOVER_MOVE has no down time.
    }

    MousePointerEvent Leave(std::uint64_t) noexcept {
        if (down_ || !hovering_) return {10, true, 0, 0, false};
        hovering_ = false;
        return {10, true, buttons(), 0, true}; // ACTION_HOVER_EXIT has no down time.
    }

    MousePointerEvent Button(int value, std::uint64_t event_time) noexcept {
        if (value == 2 || value == -2 || value == 3 || value == -3) {
            const int mask = (value == 2 || value == -2) ? 2 : 4;
            const bool press = value > 0;
            if (press == ((buttons_ & mask) != 0)) return {0, true, buttons_, 0, false};
            if (!buttons_) button_time_ = event_time;
            if (press) buttons_ |= mask;
            else buttons_ &= ~mask;
            return {press ? 11 : 12, true, buttons(), button_time_, true, mask};
        }
        if (!value) buttons_ = 0;
        if (value == 1) {
            if (down_) return {0, false, buttons(), down_time_, false};
            down_ = true;
            hovering_ = false;
            down_time_ = event_time;
            return {0, false, buttons(), down_time_, true}; // ACTION_DOWN.
        }
        if (value == -1 && down_) {
            const auto start = down_time_;
            down_ = false;
            down_time_ = 0;
            return {1, false, buttons(), start, true}; // ACTION_UP.
        }
        if (value == 0 && down_) {
            const auto start = down_time_;
            down_ = false;
            down_time_ = 0;
            return {3, false, 0, start, true}; // ACTION_CANCEL.
        }
        return {0, false, 0, event_time, false};
    }

    int buttons() const noexcept { return buttons_ | (down_ ? 1 : 0); }
    bool down() const noexcept { return down_; }
    bool hovering() const noexcept { return hovering_; }

private:
    std::uint64_t down_time_ = 0;
    bool down_ = false;
    bool hovering_ = false;
    int buttons_ = 0;
    std::uint64_t button_time_ = 0;
};

class Utf16InputDecoder final {
public:
    TextChunk Push(std::uint16_t unit) noexcept {
        TextChunk chunk;
        if (unit >= 0xd800 && unit <= 0xdbff) {
            if (pending_high_surrogate_) chunk.units[chunk.size++] = 0xfffd;
            pending_high_surrogate_ = unit;
            return chunk;
        }
        if (unit >= 0xdc00 && unit <= 0xdfff) {
            if (pending_high_surrogate_) {
                chunk.units[chunk.size++] = pending_high_surrogate_;
                chunk.units[chunk.size++] = unit;
                pending_high_surrogate_ = 0;
            } else {
                chunk.units[chunk.size++] = 0xfffd;
            }
            return chunk;
        }
        if (pending_high_surrogate_) {
            chunk.units[chunk.size++] = 0xfffd;
            pending_high_surrogate_ = 0;
        }
        chunk.units[chunk.size++] = unit;
        return chunk;
    }

    TextChunk Flush() noexcept {
        TextChunk chunk;
        if (pending_high_surrogate_) {
            chunk.units[chunk.size++] = 0xfffd;
            pending_high_surrogate_ = 0;
        }
        return chunk;
    }

private:
    std::uint16_t pending_high_surrogate_ = 0;
};

class KeyDownTimes final {
public:
    AndroidKeyTiming ForEvent(std::uint32_t virtual_key, bool key_up,
                              bool repeated,
                              std::uint32_t windows_repeat_count,
                              std::uint64_t event_time) noexcept {
        if (virtual_key >= down_times_.size()) return {event_time, 0};
        auto& down_time = down_times_[virtual_key];
        if (key_up) {
            const auto result = down_time ? down_time : event_time;
            down_time = 0;
            repeat_counts_[virtual_key] = 0;
            return {result, 0};
        }
        if (!down_time || !repeated) {
            down_time = event_time;
            repeat_counts_[virtual_key] = 0;
        } else {
            repeat_counts_[virtual_key] += std::max<std::uint32_t>(windows_repeat_count, 1);
        }
        return {down_time, static_cast<int>(repeat_counts_[virtual_key])};
    }

private:
    std::array<std::uint64_t, 256> down_times_{};
    std::array<std::uint32_t, 256> repeat_counts_{};
};

} // namespace winand::runtime
