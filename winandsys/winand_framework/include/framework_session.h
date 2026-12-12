#pragma once

#include "android_engine.h"

#include <string>

#if defined(WINAND_FRAMEWORK_BUILD)
#define WINAND_FRAMEWORK_API __declspec(dllexport)
#else
#define WINAND_FRAMEWORK_API __declspec(dllimport)
#endif

namespace winand::framework {

class WINAND_FRAMEWORK_API Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    int Start(const WinAndGuestV1& guest, std::wstring& error);
    void Stop() noexcept;
    void Surface(const WinAndSurfaceV1* surface) const;
    void TaskSurface(const WinAndTaskSurfaceV3* surface) const;
    void Activity(WinAndActivityV1 state) const;
    void Input(const WinAndInputV1& input) const;
    void Wake() const noexcept;
    bool SupportsWake() const noexcept;
    bool SupportsTaskSurfaces() const noexcept;
    int Frame(WinAndFrameV1& frame) const;
    int TaskFrame(WinAndTaskFrameV3& frame) const;
    int RunWindow(const WinAndGuestV1& guest, std::wstring& error);

private:
    HMODULE module_ = nullptr;
    const WinAndAndroidEngineV1* engine_ = nullptr;
    const WinAndAndroidEngineV2* engine_v2_ = nullptr;
    const WinAndAndroidEngineV3* engine_v3_ = nullptr;
    void* session_ = nullptr;
};

} // namespace winand::framework
