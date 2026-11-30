#pragma once

#include <windows.h>
#include <concepts>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace winand::devtools {

// ============================================================================
// 1. MODERN EVENT-DRIVEN MESSAGE LOOP (Dialog Keys + Accelerators + Thread Invoke)
// ============================================================================

class CMessageLoop {
public:
    CMessageLoop() noexcept : thread_id_(::GetCurrentThreadId()) {}

    // Optional: Enable Tab/Shift+Tab/Enter navigation for child controls inside `dialogRoot`
    void SetDialogRoot(HWND root) noexcept { dialog_root_ = root; }

    // Optional: Bind keyboard shortcuts (e.g., F12, Ctrl+Shift+C)
    void SetAccelerators(HWND target, HACCEL accel) noexcept {
        accel_target_ = target;
        accel_ = accel;
    }

    // Thread-safe: Queue a callable from any background thread to run on the UI thread
    template<std::invocable Fn>
    void Post(Fn&& fn) {
        {
            std::scoped_lock lock(queue_mutex_);
            tasks_.emplace_back(std::forward<Fn>(fn));
        }
        ::PostThreadMessageW(thread_id_, WM_NULL, 0, 0); // Wake GetMessageW immediately!
    }

    template<auto Handler, class Target>
    void BindMessageFilter(Target& target) noexcept {
        filter_target_ = &target;
        filter_ = [](void* context, const MSG& message) noexcept {
            return (static_cast<Target*>(context)->*Handler)(message);
        };
    }

    // Standard blocking event loop (0% CPU when idle)
    int Run() noexcept {
        MSG msg{};
        BOOL status = 0;

        while ((status = ::GetMessageW(&msg, nullptr, 0, 0)) > 0) {
            DrainPostedTasks();
            if (PreTranslate(msg)) continue;
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }

        DrainPostedTasks();
        return status < 0 ? 1 : static_cast<int>(msg.wParam);
    }

    // Idle-aware loop: Runs `onIdle()` whenever the message queue is empty
    // Returns true if more idle work remains, false to sleep until next OS event
    template<class IdleFn>
        requires std::predicate<IdleFn&>
    int RunWithIdle(IdleFn&& onIdle) noexcept {
        MSG msg{};
        for (;;) {
            while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    DrainPostedTasks();
                    return static_cast<int>(msg.wParam);
                }
                DrainPostedTasks();
                if (PreTranslate(msg)) continue;
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }

            DrainPostedTasks();

            if (!onIdle()) {
                // Sleep cleanly with 0% CPU until a window message or Post() arrives
                ::WaitMessage();
            }
        }
    }

    static void Quit(int exitCode = 0) noexcept {
        ::PostQuitMessage(exitCode);
    }

private:
    bool PreTranslate(MSG& msg) const noexcept {
        if (filter_ && filter_(filter_target_, msg)) return true;
        // 1. Keyboard accelerators first
        if (accel_ && accel_target_ && ::TranslateAcceleratorW(accel_target_, accel_, &msg)) {
            return true;
        }
        // 2. Tab / Shift+Tab / Arrow / Enter dialog navigation across WS_TABSTOP controls
        if (dialog_root_ && ::IsDialogMessageW(dialog_root_, &msg)) {
            return true;
        }
        return false;
    }

    void DrainPostedTasks() noexcept {
        std::vector<std::move_only_function<void()>> batch;
        {
            std::scoped_lock lock(queue_mutex_);
            if (tasks_.empty()) return;
            batch.swap(tasks_);
        }
        for (auto& task : batch) {
            if (task) task();
        }
    }

    DWORD thread_id_ = 0;
    HWND dialog_root_ = nullptr;
    void* filter_target_ = nullptr;
    bool (*filter_)(void*, const MSG&) noexcept = nullptr;
    HWND accel_target_ = nullptr;
    HACCEL accel_ = nullptr;

    std::mutex queue_mutex_;
    std::vector<std::move_only_function<void()>> tasks_;
};

} // namespace winand::devtools
