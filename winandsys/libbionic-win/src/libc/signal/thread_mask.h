#pragma once

#include "libc/signal.h"
#include <condition_variable>
#include <mutex>
#include <vector>

namespace bionic {
struct ThreadSignals {
    std::mutex mutex;
    std::condition_variable changed;
    bionic_sigset_t blocked = 0;
    bionic_sigset_t pending = 0;
    std::vector<bionic_siginfo_t> queued;
};
bionic_sigset_t thread_signal_mask() noexcept;
void attach_thread_signals(ThreadSignals* state) noexcept;
int queue_thread_signal(ThreadSignals& state, int signal);
}
