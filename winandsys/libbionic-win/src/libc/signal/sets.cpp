#include "libc/signal.h"
#include "libc/errno.h"

namespace {

int invalid_signal() {
    errno = 22;
    return -1;
}

bool valid(const bionic_sigset_t* set, int signal) {
    return set && signal >= 1 && signal <= 64;
}

uint64_t signal_bit(int signal) {
    return uint64_t{1} << (signal - 1);
}

} // namespace

int sigemptyset(bionic_sigset_t* set) {
    if (!set) return invalid_signal();
    *set = 0;
    return 0;
}

int sigfillset(bionic_sigset_t* set) {
    if (!set) return invalid_signal();
    *set = UINT64_MAX;
    return 0;
}

int sigaddset(bionic_sigset_t* set, int signal) {
    if (!valid(set, signal)) return invalid_signal();
    *set |= signal_bit(signal);
    return 0;
}

int sigdelset(bionic_sigset_t* set, int signal) {
    if (!valid(set, signal)) return invalid_signal();
    *set &= ~signal_bit(signal);
    return 0;
}

int sigismember(const bionic_sigset_t* set, int signal) {
    if (!valid(set, signal)) return invalid_signal();
    return (*set & signal_bit(signal)) != 0;
}

int sigemptyset64(bionic_sigset_t* set) {
    return sigemptyset(set);
}

int sigfillset64(bionic_sigset_t* set) {
    return sigfillset(set);
}

int sigaddset64(bionic_sigset_t* set, int signal) {
    return sigaddset(set, signal);
}

int sigdelset64(bionic_sigset_t* set, int signal) {
    return sigdelset(set, signal);
}

int sigismember64(const bionic_sigset_t* set, int signal) {
    return sigismember(set, signal);
}

int __libc_current_sigrtmin() {
    // Linux starts at 32 and Android reserves ten signals for libc and the runtime.
    return 42;
}

int __libc_current_sigrtmax() {
    return 64;
}
