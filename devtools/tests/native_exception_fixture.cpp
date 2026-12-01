#include <windows.h>
#include <cstdio>
#include <stdexcept>

__declspec(noinline) void caught_cpp() {
    try { throw std::runtime_error("caught C++ exception"); }
    catch (const std::runtime_error&) { std::puts("caught C++"); }
}
__declspec(noinline) void caught_seh() {
    __try { RaiseException(0xE0421001, 0, 0, nullptr); }
    __except(EXCEPTION_EXECUTE_HANDLER) { std::puts("caught SEH"); }
}
int main() {
    caught_cpp();
    caught_seh();
    RaiseException(0xE0421002, 0, 0, nullptr);
    return 0;
}
