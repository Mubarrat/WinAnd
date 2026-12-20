#include "libc/tls.h"

#include <Windows.h>

#include <array>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <thread>
#include <utility>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <size_t ThreadCount>
void run_thread(uintptr_t fs_base, uintptr_t gs_base, size_t index,
                std::array<winand_guest_thread_state*, ThreadCount>& states,
                std::barrier<>& state_created) {
    const bool peek_was_empty = winand_guest_thread_state_peek() == nullptr;
    auto* state = winand_guest_thread_state_current();
    states[index] = state;
    state_created.arrive_and_wait();

    require(peek_was_empty, "peek created or exposed state before current() was called");
    require(state != nullptr, "thread state allocation failed");
    for (size_t other = 0; other < states.size(); ++other) {
        require(states[other] != nullptr,
                "one host thread failed to create its guest state");
        if (other != index)
            require(states[other] != state,
                    "two host threads shared one guest state object");
    }
    require(winand_guest_thread_state_peek() == state, "peek did not return current state");
    require(state->host_tid == GetCurrentThreadId(), "state has the wrong host thread id");
    winand_set_guest_fs_base(fs_base);
    winand_set_guest_gs_base(gs_base);
    require(winand_guest_thread_state_current() == state, "current state changed unexpectedly");
    require(state->guest_fs_base == fs_base, "guest FS base did not update");
    require(state->guest_gs_base == gs_base, "guest GS base did not update");
    require(state->bionic_tcb == reinterpret_cast<void*>(fs_base),
            "Bionic TCB pointer did not follow guest FS base");
    require(winand_guest_thread_state_fs_generation() == 1, "guest FS generation mismatch");
    require(winand_guest_thread_state_gs_generation() == 1, "guest GS generation mismatch");

    winand_cleanup_guest_thread();
    require(winand_guest_thread_state_peek() == nullptr, "cleanup left a stale TEB anchor");

    auto* reinitialized = winand_guest_thread_state_current();
    require(reinitialized == state, "thread-local state storage changed unexpectedly");
    require(reinitialized->host_tid == GetCurrentThreadId(),
            "reinitialized state has the wrong host thread id");
    require(reinitialized->guest_fs_base == fs_base &&
            reinitialized->guest_gs_base == gs_base,
            "reinitialized state did not recover the current guest segment bases");
    require(reinitialized->guest_fs_generation == 1 &&
            reinitialized->guest_gs_generation == 1,
            "anchor cleanup reset guest segment generations");
    winand_cleanup_guest_thread();
    require(winand_guest_thread_state_peek() == nullptr,
            "second cleanup left a stale TEB anchor");
}

} // namespace

int main() {
    try {
        constexpr std::array<std::pair<uintptr_t, uintptr_t>, 2> bases{{
            {0x11110000, 0x22220000},
            {0x33330000, 0x44440000},
        }};
        std::array<std::exception_ptr, bases.size()> errors{};
        std::array<winand_guest_thread_state*, bases.size()> states{};
        std::barrier state_created(static_cast<std::ptrdiff_t>(bases.size()));
        std::array<std::thread, bases.size()> threads;
        for (size_t index = 0; index < bases.size(); ++index) {
            threads[index] = std::thread([&, index] {
                try {
                    run_thread(bases[index].first, bases[index].second,
                               index, states, state_created);
                } catch (...) {
                    errors[index] = std::current_exception();
                }
            });
        }
        for (auto& thread : threads) thread.join();
        for (const auto& error : errors) {
            if (error) std::rethrow_exception(error);
        }

        std::cout << "guest thread state isolation and cleanup passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
