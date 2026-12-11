#include "art_input_mapping.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void TestKeyCodes() {
    using winand::runtime::AndroidKeyCode;
    using winand::runtime::IsTextProducingKey;
    Require(AndroidKeyCode('A') == 29 && AndroidKeyCode('Z') == 54,
        "Letter VK mapping is incorrect");
    Require(AndroidKeyCode('0') == 7 && AndroidKeyCode('9') == 16,
        "Digit VK mapping is incorrect");
    Require(AndroidKeyCode(VK_OEM_COMMA) == 55 && AndroidKeyCode(VK_OEM_PERIOD) == 56 &&
        AndroidKeyCode(VK_OEM_2) == 76,
        "Punctuation VK mapping is incorrect");
    Require(AndroidKeyCode(VK_SHIFT) == 59 && AndroidKeyCode(VK_CONTROL) == 113 &&
        AndroidKeyCode(VK_MENU) == 57 && AndroidKeyCode(VK_RSHIFT) == 60 &&
        AndroidKeyCode(VK_RCONTROL) == 114 && AndroidKeyCode(VK_RMENU) == 58,
        "Modifier VK mapping is incorrect");
    Require(AndroidKeyCode(VK_NUMPAD0) == 144 && AndroidKeyCode(VK_NUMPAD9) == 153 &&
        AndroidKeyCode(VK_DIVIDE) == 154 && AndroidKeyCode(VK_ADD) == 157,
        "Numeric keypad VK mapping is incorrect");
    Require(AndroidKeyCode(VK_LEFT) == 21 && AndroidKeyCode(VK_F12) == 142 &&
        AndroidKeyCode(VK_F13) == 0,
        "Navigation or unsupported VK mapping is incorrect");
    Require(IsTextProducingKey('A') && IsTextProducingKey(VK_NUMPAD1) &&
        IsTextProducingKey(VK_OEM_7) && !IsTextProducingKey(VK_LEFT) &&
        !IsTextProducingKey(VK_RETURN),
        "Text-producing key classification is incorrect");
}

void TestKeyDownTimes() {
    winand::runtime::KeyDownTimes keys;
    const auto first = keys.ForEvent('A', false, false, 1, 100);
    const auto repeated = keys.ForEvent('A', false, true, 1, 125);
    const auto repeated_again = keys.ForEvent('A', false, true, 1, 135);
    const auto released = keys.ForEvent('A', true, true, 1, 150);
    const auto next_press = keys.ForEvent('A', false, false, 1, 200);
    Require(first.down_time == 100 && first.repeat_count == 0,
        "Initial key-down timing is incorrect");
    Require(repeated.down_time == 100 && repeated.repeat_count == 1 &&
        repeated_again.down_time == 100 && repeated_again.repeat_count == 2,
        "Repeated key-down did not retain its original down-time and increasing repeat count");
    Require(released.down_time == 100 && released.repeat_count == 0,
        "Key-up did not retain its matching key-down time");
    Require(next_press.down_time == 200,
        "A new key press reused a stale down-time");
}

void TestUtf16Input() {
    winand::runtime::Utf16InputDecoder text;
    auto chunk = text.Push(0xd83d);
    Require(chunk.size == 0, "A leading UTF-16 surrogate was committed by itself");
    chunk = text.Push(0xde00);
    Require(chunk.size == 2 && chunk.units[0] == 0xd83d && chunk.units[1] == 0xde00,
        "A supplementary character was not kept as a UTF-16 surrogate pair");
    chunk = text.Push(0xd800);
    Require(chunk.size == 0, "A second high surrogate was committed before its pair");
    chunk = text.Push('x');
    Require(chunk.size == 2 && chunk.units[0] == 0xfffd && chunk.units[1] == 'x',
        "An unmatched high surrogate was not replaced before ordinary text");
    chunk = text.Push(0xdc00);
    Require(chunk.size == 1 && chunk.units[0] == 0xfffd,
        "An unmatched low surrogate was not replaced");
    text.Push(0xd800);
    chunk = text.Flush();
    Require(chunk.size == 1 && chunk.units[0] == 0xfffd,
        "A pending high surrogate was not safely flushed");
}

void TestMousePointerState() {
    winand::runtime::MousePointerState pointer;
    const auto hover = pointer.Move(100);
    Require(hover.dispatch && hover.generic && hover.action == 9 &&
        hover.down_time == 0 && hover.button_state == 0 && pointer.hovering(),
        "The first idle pointer move did not enter Android hover dispatch");
    const auto hover_move = pointer.Move(105);
    Require(hover_move.dispatch && hover_move.generic && hover_move.action == 7 &&
        hover_move.down_time == 0 && hover_move.button_state == 0,
        "An idle pointer move did not remain in Android hover dispatch");
    const auto hover_exit = pointer.Leave(108);
    Require(hover_exit.dispatch && hover_exit.generic && hover_exit.action == 10 &&
        !pointer.hovering() && hover_exit.down_time == 0,
        "Leaving the host window did not exit Android hover dispatch");

    const auto down = pointer.Button(1, 110);
    Require(down.dispatch && !down.generic && down.action == 0 && pointer.down() &&
        down.down_time == 110 && down.button_state == 1,
        "A primary button press did not begin a pointer gesture");
    Require(winand::runtime::AndroidPointerSource(down) == 0x00001002 &&
        winand::runtime::AndroidPointerToolType(down) == 1,
        "A pressed mouse gesture was not routed through Android touch dispatch");

    const auto move = pointer.Move(120);
    Require(move.dispatch && !move.generic && move.action == 2 &&
        move.down_time == 110 && move.button_state == 1,
        "Pointer movement during a press lost the gesture state");

    const auto cancel = pointer.Button(0, 125);
    Require(cancel.dispatch && !cancel.generic && cancel.action == 3 && !pointer.down() &&
        cancel.down_time == 110 && cancel.button_state == 0,
        "Lost mouse capture did not cancel the active pointer gesture");
    Require(!pointer.Button(0, 130).dispatch,
        "A duplicate capture-loss notification dispatched a second cancellation");

    const auto second_down = pointer.Button(1, 140);
    const auto up = pointer.Button(-1, 150);
    Require(second_down.down_time == 140 && up.action == 1 && !pointer.down() &&
        up.down_time == 140,
        "A new pointer gesture did not complete with its matching up event");
}

void TestWheelAxes() {
    using winand::runtime::AndroidWheelAxis;
    using winand::runtime::AndroidWheelDistance;
    Require(AndroidWheelAxis(false) == 9 && AndroidWheelAxis(true) == 10,
        "vertical and horizontal Windows wheel input used the wrong Android axes");
    Require(AndroidWheelDistance(120) == 1.0f && AndroidWheelDistance(-240) == -2.0f,
        "wheel delta normalization lost Windows direction or notch magnitude");
}

} // namespace

int main() {
    try {
        TestKeyCodes();
        TestKeyDownTimes();
        TestUtf16Input();
        TestMousePointerState();
        TestWheelAxes();
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
