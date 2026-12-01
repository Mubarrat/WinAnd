#pragma once

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace winand::devtools {

// Only the managed worker installs this thread-local scope. The native DAP
// loop may update the state even while a JDWP transaction is in flight.
struct JdwpRunState {
    std::atomic<bool> native_stopped{false};
    std::atomic<bool> cancelled{false};
};
inline thread_local const JdwpRunState* jdwp_run_state = nullptr;
class JdwpRunScope {
public:
    explicit JdwpRunScope(const JdwpRunState& state) noexcept : previous_(jdwp_run_state) { jdwp_run_state = &state; }
    ~JdwpRunScope() { jdwp_run_state = previous_; }
    JdwpRunScope(const JdwpRunScope&) = delete;
    JdwpRunScope& operator=(const JdwpRunScope&) = delete;
private:
    const JdwpRunState* previous_;
};

class JdwpTransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline void CheckJdwpCancelled() {
    if (jdwp_run_state && jdwp_run_state->cancelled.load())
        throw JdwpTransportError("JDWP session cancelled");
}
inline void WaitForJdwpRunnable() {
    CheckJdwpCancelled();
    while (jdwp_run_state && jdwp_run_state->native_stopped.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CheckJdwpCancelled();
    }
}
class JdwpDeadline {
public:
    explicit JdwpDeadline(std::chrono::milliseconds timeout) : timeout_(timeout), deadline_(Clock::now()+timeout) {}
    void Check() {
        CheckJdwpCancelled();
        if (jdwp_run_state && jdwp_run_state->native_stopped.load()) {
            WaitForJdwpRunnable();
            deadline_ = Clock::now()+timeout_;
        }
        if (Clock::now() >= deadline_) throw JdwpTransportError("JDWP reply timed out");
    }
private:
    using Clock = std::chrono::steady_clock;
    std::chrono::milliseconds timeout_;
    Clock::time_point deadline_;
};

} // namespace winand::devtools
