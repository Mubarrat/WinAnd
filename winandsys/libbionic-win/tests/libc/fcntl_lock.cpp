#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>

void run_fcntl_lock_tests() {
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
