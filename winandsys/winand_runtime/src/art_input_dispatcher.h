#pragma once

#include "android_engine.h"

#include <string>

namespace winand::runtime {

class JavaVmSession;

class ArtInputDispatcher final {
public:
    bool Dispatch(JavaVmSession& vm, const WinAndInputV1& input,
                  std::wstring& error);

private:
    bool DispatchPointer(JavaVmSession& vm, const WinAndInputV1& input,
                         std::wstring& error);
    bool DispatchWheel(JavaVmSession& vm, const WinAndInputV1& input,
                       std::wstring& error);
    bool DispatchKey(JavaVmSession& vm, const WinAndInputV1& input,
                     std::wstring& error);

    unsigned long long pointer_down_time_ = 0;
    bool pointer_down_ = false;
};

} // namespace winand::runtime
