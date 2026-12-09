#pragma once

#include <windows.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#if defined(WINAND_FRAMEWORK_BUILD)
#define WINAND_FRAMEWORK_API __declspec(dllexport)
#else
#define WINAND_FRAMEWORK_API __declspec(dllimport)
#endif

namespace winand::framework {

class WINAND_FRAMEWORK_API StartupWindow final {
public:
    StartupWindow() = default;
    ~StartupWindow();
    StartupWindow(const StartupWindow&) = delete;
    StartupWindow& operator=(const StartupWindow&) = delete;

    // Returns as soon as the native loading window has been created and shown.
    // Failure to create it is non-fatal to the Android launch.
    bool Start(std::wstring title, std::wstring detail);
    void Stop() noexcept;

private:
    void Run() noexcept;

    std::mutex mutex_;
    std::condition_variable ready_event_;
    std::thread thread_;
    std::wstring title_;
    std::wstring detail_;
    HWND window_ = nullptr;
    DWORD thread_id_ = 0;
    bool ready_ = false;
    bool created_ = false;
};

} // namespace winand::framework
