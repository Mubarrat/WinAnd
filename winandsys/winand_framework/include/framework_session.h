#pragma once

#include "android_engine.h"

#include <string>

#if defined(WINAND_FRAMEWORK_BUILD)
#define WINAND_FRAMEWORK_API __declspec(dllexport)
#else
#define WINAND_FRAMEWORK_API __declspec(dllimport)
#endif

namespace winand::framework {

class StartupWindow;

class WINAND_FRAMEWORK_API Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    int Start(const WinAndGuestV1& guest, std::wstring& error);
    void Surface(const WinAndSurfaceV1* surface) const;
    void Activity(WinAndActivityV1 state) const;
    void Input(const WinAndInputV1& input) const;
    int Frame(WinAndFrameV1& frame) const;
    int RunWindow(const wchar_t* host_exe, std::wstring& error,
                  StartupWindow* startup_window = nullptr);

private:
    HMODULE module_ = nullptr;
    const WinAndAndroidEngineV1* engine_ = nullptr;
    void* session_ = nullptr;
};

} // namespace winand::framework
