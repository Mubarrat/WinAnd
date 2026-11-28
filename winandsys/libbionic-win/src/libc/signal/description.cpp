#include "libc/signal.h"
#include "libc/string.h"

#include <cstdio>

char* strsignal(int signal) {
    static constexpr const char* descriptions[] = {
        nullptr, "Hangup", "Interrupt", "Quit", "Illegal instruction", "Trap", "Aborted",
        "Bus error", "Floating point exception", "Killed", "User signal 1", "Segmentation fault",
        "User signal 2", "Broken pipe", "Alarm clock", "Terminated", "Stack fault",
        "Child exited", "Continue", "Stopped (signal)", "Stopped", "Stopped (tty input)",
        "Stopped (tty output)", "Urgent I/O condition", "CPU time limit exceeded",
        "File size limit exceeded", "Virtual timer expired", "Profiling timer expired",
        "Window size changed", "I/O possible", "Power failure"
    };
    if (signal > 0 && signal < 31) return const_cast<char*>(descriptions[signal]);
    static thread_local char text[64];
    const int minimum = __libc_current_sigrtmin();
    const bool realtime = signal >= minimum && signal <= __libc_current_sigrtmax();
    std::snprintf(text, sizeof(text), "%s signal %d",
        realtime ? "Real-time" : "Unknown", realtime ? signal - minimum : signal);
    return text;
}
