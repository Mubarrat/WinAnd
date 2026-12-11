#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/link.h"
#include "libc/unistd.h"

#include <Windows.h>

#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <cstring>

namespace {

void RuntimeApiTestMarker() {}

void TestPosixFadvise() {
    wchar_t temporary[MAX_PATH]{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(std::size(temporary)), temporary);
    if (!length || length >= std::size(temporary)) std::abort();
    const auto host = std::filesystem::path(temporary) /
        (L"winand-fadvise-" + std::to_wstring(GetCurrentProcessId()) + L".db");
    const auto native = host.wstring();
    std::string guest = "/mnt/";
    guest.push_back(static_cast<char>(native[0] >= L'a' ? native[0] - L'a' + L'A' : native[0]));
    guest.append(native.begin() + 2, native.end());
    for (auto& value : guest) if (value == '\\') value = '/';

    const int fd = open(guest.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) std::abort();
    errno = 77;
    if (posix_fadvise(fd, 0, 128, POSIX_FADV_SEQUENTIAL) != 0 || errno != 77 ||
        posix_fadvise(fd, -1, 0, POSIX_FADV_NORMAL) != EINVAL || errno != 77 ||
        posix_fadvise(fd, 0, 0, 99) != EINVAL || errno != 77 ||
        posix_fadvise(-1, 0, 0, POSIX_FADV_NORMAL) != EBADF || errno != 77)
        std::abort();
    if (close(fd) != 0) std::abort();
    std::error_code error;
    std::filesystem::remove(host, error);
    if (error) std::abort();
}

void TestRegisteredJitCodeRange() {
    const auto* begin = reinterpret_cast<const void*>(&RuntimeApiTestMarker);
    const auto address = reinterpret_cast<uintptr_t>(begin);
    if (winand_register_guest_jit_code_range(begin, 1) != 0 ||
        !winand_is_guest_code_range(address, 1) ||
        winand_is_guest_code_range(address, 2)) std::abort();
    winand_unregister_guest_jit_code_range(begin, 1);
    if (winand_is_guest_code_range(address, 1)) std::abort();
}

void TestGuestEnvironmentPublication() {
    const HMODULE bionic = GetModuleHandleW(L"libbionic-win.dll");
    using SetEnvironment = int (BIONIC_CALL *)(const char*, const char*, int);
    using GetEnvironment = char* (BIONIC_CALL *)(const char*);
    const auto set_environment = reinterpret_cast<SetEnvironment>(
        GetProcAddress(bionic, "setenv"));
    const auto get_environment = reinterpret_cast<GetEnvironment>(
        GetProcAddress(bionic, "getenv"));
    if (!bionic || !set_environment || !get_environment ||
        set_environment("WINAND_RUNTIME_API_TEST", "visible", 1) != 0) std::abort();
    const auto* value = get_environment("WINAND_RUNTIME_API_TEST");
    if (!value || std::strcmp(value, "visible") != 0) std::abort();
}

} // namespace

int main() {
    TestPosixFadvise();
    TestRegisteredJitCodeRange();
    TestGuestEnvironmentPublication();
}
