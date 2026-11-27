#include <windows.h>

int main() {
    wchar_t name[128]{};
    if (!GetEnvironmentVariableW(L"WINAND_SERVICE_STOP_EVENT", name, 128))
        return 1;
    const auto signal = OpenEventW(SYNCHRONIZE, FALSE, name);
    if (!signal)
        return 2;
    const auto result = WaitForSingleObject(signal, 120000);
    CloseHandle(signal);
    return result == WAIT_OBJECT_0 ? 0 : 3;
}
