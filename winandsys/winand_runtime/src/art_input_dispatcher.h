#pragma once

#include "android_engine.h"
#include "art_input_mapping.h"

#include <string>

namespace winand::runtime {

class JavaVmSession;

class ArtInputDispatcher final {
public:
    bool Dispatch(JavaVmSession& vm, const WinAndInputV1& input,
                  std::wstring& error);
    unsigned handled_hover_actions() const noexcept { return handled_hover_actions_; }
    unsigned hover_actions() const noexcept { return hover_actions_; }
    bool last_event_dispatched() const noexcept { return last_event_dispatched_; }
    bool last_used_view_root_raw_dispatch() const noexcept {
        return last_used_view_root_raw_dispatch_;
    }

private:
    bool DispatchPointer(JavaVmSession& vm, const WinAndInputV1& input,
                         std::wstring& error);
    bool DispatchWheel(JavaVmSession& vm, const WinAndInputV1& input,
                       std::wstring& error);
    bool DispatchKey(JavaVmSession& vm, const WinAndInputV1& input,
                     std::wstring& error);
    bool DispatchText(JavaVmSession& vm, const WinAndInputV1& input,
                      std::wstring& error);

    MousePointerState pointer_state_;
    TouchState touch_state_;
    KeyDownTimes key_down_times_;
    Utf16InputDecoder text_decoder_;
    unsigned hover_actions_ = 0;
    unsigned handled_hover_actions_ = 0;
    bool last_event_dispatched_ = false;
    bool last_used_view_root_raw_dispatch_ = false;
};

} // namespace winand::runtime
