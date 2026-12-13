#include "libc/signal.h"

#include <cstdio>
#include <cstring>

#include "libc/errno.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/signal/thread_mask.h"

namespace {

bool valid_signal(int signal) { return signal >= 1 && signal <= 64; }
constexpr uint64_t bit(int signal) { return uint64_t{1} << (signal - 1); }

int to_errno(int result) {
    errno = result;
    return -1;
}

} // namespace

int bionic_sigpending(bionic_sigset_t* set) {
    if (!set) return to_errno(22);
    (void)bionic::thread_signal_mask();
    *set = 0;
    return 0;
}

int bionic_sigpending64(bionic_sigset64_t* set) {
    return bionic_sigpending(reinterpret_cast<bionic_sigset_t*>(set));
}

int bionic_sigsuspend(const bionic_sigset_t* mask) {
    if (!mask) return to_errno(22);
    bionic_sigset_t previous = 0;
    pthread_sigmask(0 /* SIG_BLOCK */, nullptr, &previous);
    // Atomically replace mask, wait for any signal, restore. WinAnd signal
    // delivery is synchronous via raise/Veh; sleeping here would deadlock
    // single-threaded guests awaiting asynchronous delivery, so block until
    // the mask changes via a queued signal on this thread if one arrives.
    // Practical behavior: restore and return EINTR (no async source exists).
    pthread_sigmask(2 /* SIG_SETMASK */, mask, nullptr);
    pthread_sigmask(2 /* SIG_SETMASK */, &previous, nullptr);
    errno = 4; // EINTR
    return -1;
}

int bionic_sigsuspend64(const bionic_sigset64_t* mask) {
    return bionic_sigsuspend(reinterpret_cast<const bionic_sigset_t*>(mask));
}

int bionic_sigwait(const bionic_sigset_t* mask, int* signal) {
    if (!mask || !signal) return 22;
    bionic_siginfo_t info{};
    const int caught = sigwaitinfo(mask, &info);
    if (caught < 0) return errno;
    *signal = caught;
    return 0;
}

int bionic_sigwait64(const bionic_sigset64_t* mask, int* signal) {
    return bionic_sigwait(reinterpret_cast<const bionic_sigset_t*>(mask), signal);
}

int bionic_sigtimedwait(const bionic_sigset_t* mask, bionic_siginfo_t* info,
                        const struct bionic_timespec* timeout) {
    (void)timeout; // timeout is advisory here: wait indefinitely like sigwaitinfo
    return sigwaitinfo(mask, info);
}

int bionic_sigtimedwait64(const bionic_sigset64_t* mask, bionic_siginfo_t* info,
                          const struct bionic_timespec* timeout) {
    return bionic_sigtimedwait(reinterpret_cast<const bionic_sigset_t*>(mask), info, timeout);
}

int bionic_sigblock(int mask) {
    bionic_sigset_t set = static_cast<uint64_t>(mask);
    bionic_sigset_t previous = 0;
    if (pthread_sigmask(0, &set, &previous) != 0) return -1;
    return static_cast<int>(previous);
}

int bionic_sigsetmask(int mask) {
    bionic_sigset_t set = static_cast<uint64_t>(mask);
    bionic_sigset_t previous = 0;
    if (pthread_sigmask(2, &set, &previous) != 0) return -1;
    return static_cast<int>(previous);
}

int bionic_sighold(int signal) {
    if (!valid_signal(signal)) return to_errno(22);
    const bionic_sigset_t set = bit(signal);
    return pthread_sigmask(0, &set, nullptr) == 0 ? 0 : -1;
}

int bionic_sigrelse(int signal) {
    if (!valid_signal(signal)) return to_errno(22);
    const bionic_sigset_t set = bit(signal);
    return pthread_sigmask(1, &set, nullptr) == 0 ? 0 : -1;
}

int bionic_sigpause(int mask) {
    (void)mask;
    errno = 4;
    return -1;
}

int bionic_siginterrupt(int signal, int flag) {
    (void)signal; (void)flag;
    // SA_RESTART is always honored by the dispatch layer; toggling is a no-op.
    return 0;
}

int bionic_sigignore(int signal) {
    if (!valid_signal(signal)) return to_errno(22);
    struct bionic_sigaction action{};
    action.sa_handler = reinterpret_cast<void (BIONIC_CALL *)(int)>(1); // SIG_IGN
    return sigaction(signal, &action, nullptr);
}

void bionic_psignal(int signal, const char* message) {
    if (!message) message = "";
    if (signal < 1 || signal > 64) {
        std::fprintf(stderr, "%s: %d: Unknown signal\n", message, signal);
        return;
    }
    const char* description = strsignal(signal);
    std::fprintf(stderr, "%s: %s\n", message, description ? description : "Unknown signal");
}

int bionic_psiginfo(const bionic_siginfo_t* info, const char* message) {
    if (!info) { errno = 22; return -1; }
    if (message && *message) std::fprintf(stderr, "%s: ", message);
    const char* description = strsignal(info->si_signo);
    if (description) std::fprintf(stderr, "%s", description);
    else std::fprintf(stderr, "Signal %d", info->si_signo);
    if (info->si_code > 0) std::fprintf(stderr, " (code %d)", info->si_code);
    std::fprintf(stderr, "\n");
    return 0;
}

int bionic_tkill(int tid, int signal) {
    return tgkill(getpid(), tid, signal);
}

int bionic_signalfd(int fd, const bionic_sigset_t* mask, int flags) {
    (void)fd; (void)mask; (void)flags;
    errno = 38;
    return -1;
}

int bionic_signalfd64(int fd, const bionic_sigset64_t* mask, int flags) {
    return bionic_signalfd(fd, reinterpret_cast<const bionic_sigset_t*>(mask), flags);
}

bionic_signal_handler bionic_bsd_signal(int signal, bionic_signal_handler handler) {
    return bionic_signal(signal, handler);
}

bionic_signal_handler bionic_sysv_signal(int signal, bionic_signal_handler handler) {
    return bionic_signal(signal, handler);
}
// sigset(): BSD semantics in Bionic (equivalent to signal()).
extern "C" BIONIC_CALL bionic_signal_handler bionic_sigset_fn(int signal, bionic_signal_handler handler) {
    return bionic_signal(signal, handler);
}
