#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/link.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>

void run_fcntl_lock_tests() {
    const auto code = reinterpret_cast<const void*>(&run_fcntl_lock_tests);
    if (winand_register_guest_jit_code_range(code, 1) != 0 ||
        !winand_is_guest_code_range(reinterpret_cast<uintptr_t>(code), 1)) std::abort();
    winand_unregister_guest_jit_code_range(code, 1);
    if (winand_is_guest_code_range(reinterpret_cast<uintptr_t>(code), 1)) std::abort();

    wchar_t temporary[MAX_PATH]{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(std::size(temporary)), temporary);
    if (!length || length >= std::size(temporary)) std::abort();
    const auto host = std::filesystem::path(temporary) /
        (L"winand-fcntl-lock-" + std::to_wstring(GetCurrentProcessId()) + L".db");
    const auto native = host.wstring();
    std::string guest = "/mnt/";
    guest.push_back(static_cast<char>(native[0] >= L'a' ? native[0] - L'a' + L'A' : native[0]));
    guest.append(native.begin() + 2, native.end());
    for (auto& value : guest)
        if (value == '\\') value = '/';

    const int first = open(guest.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC |
                           O_NOFOLLOW | O_LARGEFILE, 0600);
    if (first < 0) std::abort();
    if ((fcntl(first, F_GETFL) & O_LARGEFILE) == 0) std::abort();
    errno = 77;
    if (posix_fadvise(first, 0, 128, POSIX_FADV_SEQUENTIAL) != 0 || errno != 77)
        std::abort();
    if (posix_fadvise(first, -1, 0, POSIX_FADV_NORMAL) != EINVAL || errno != 77)
        std::abort();
    if (posix_fadvise(first, 0, 0, 99) != EINVAL || errno != 77)
        std::abort();
    if (posix_fadvise(-1, 0, 0, POSIX_FADV_NORMAL) != EBADF || errno != 77)
        std::abort();

    bionic_flock request{F_WRLCK, SEEK_SET, 0, 128, 0};
    if (fcntl(first, F_SETLK, &request) != 0) std::abort();
    bionic_flock query{F_WRLCK, SEEK_SET, 0, 128, 0};
    if (fcntl(first, F_GETLK, &query) != 0 || query.l_type != F_UNLCK) std::abort();
    request.l_type = F_UNLCK;
    if (fcntl(first, F_SETLK, &request) != 0) std::abort();
    if (close(first) != 0) std::abort();
    std::error_code ec;
    std::filesystem::remove(host, ec);
    if (ec) std::abort();
}
