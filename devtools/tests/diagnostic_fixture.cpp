#include <chrono>
#include <cstdio>
#include <thread>
#include <windows.h>

int main() {
    std::fputs("Launching diagnostic fixture\n", stderr);
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::fputs("Diagnostic fixture completed.\n", stderr);
    std::fprintf(stderr, "WINAND_DIAGNOSTIC {\"protocolVersion\":1,\"event\":\"fixture.completed\","
        "\"stage\":\"fixture\",\"severity\":\"information\",\"message\":\"Fixture completed\","
        "\"timestamp\":\"2026-12-01T02:30:00.000Z\",\"processId\":%lu,\"threadId\":%lu}\n",
        ::GetCurrentProcessId(), ::GetCurrentThreadId());
    return 23;
}
