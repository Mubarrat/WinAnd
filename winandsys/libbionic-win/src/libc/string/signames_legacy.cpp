#include "libc/string.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "libc/errno.h"

namespace {
constexpr const char* signal_names[] = {
    "", "SIGHUP", "SIGINT", "SIGQUIT", "SIGILL", "SIGTRAP", "SIGABRT", "SIGBUS",
    "SIGFPE", "SIGKILL", "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE", "SIGALRM",
    "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN",
    "SIGTTOU", "SIGURG", "SIGXCPU", "SIGXFSZ", "SIGVTALRM", "SIGPROF", "SIGWINCH",
    "SIGIO", "SIGPWR", "SIGSYS",
};
constexpr int signal_name_count = 32; // 0..31 standard names
}

int sig2str(int signal, char* name) {
    if (signal < 0 || signal >= signal_name_count || !name) { errno = 22; return -1; }
    if (signal == 0) { name[0] = '\0'; return 0; }
    std::strcpy(name, signal_names[signal]);
    return 0;
}

int bionic_str2sig(const char* name, int* signal) {
    if (!name || !signal) { errno = 22; return -1; }
    // Accept "SIGINT", "INT" (with optional SIG prefix), or a decimal number.
    const char* text = name;
    char* end = nullptr;
    const long numeric = strtol(text, &end, 10);
    if (end && *end == '\0' && numeric >= 1 && numeric < signal_name_count) {
        *signal = static_cast<int>(numeric);
        return 0;
    }
    if (std::strncmp(text, "SIG", 3) == 0) text += 3;
    if (!*text) { errno = 22; return -1; }
    for (int i = 1; i < signal_name_count; ++i) {
        const char* candidate = signal_names[i] + 3; // skip "SIG"
        if (std::strcmp(text, candidate) == 0) {
            *signal = i;
            return 0;
        }
    }
    errno = 22;
    return -1;
}
