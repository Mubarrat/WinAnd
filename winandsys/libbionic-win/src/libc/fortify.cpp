#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "libc/fcntl.h"
#include "libc/unistd.h"

namespace {

[[noreturn]] void fail(const char* message) {
    std::fputs(message, stderr);
    std::abort();
}

void check_size(size_t size, size_t capacity, const char* message) {
    if (size > capacity) fail(message);
}

void check_open_flags(int flags) {
    // Linux O_TMPFILE includes O_DIRECTORY and also requires a mode argument.
    constexpr int temporary_file = 020000000 | O_DIRECTORY;
    if ((flags & O_CREAT) || (flags & temporary_file) == temporary_file) {
        fail("FORTIFY: open called without a required mode argument\n");
    }
}

} // namespace

extern "C" {

BIONIC_API void __stack_chk_fail() {
    fail("libc: stack corruption detected\n");
}

BIONIC_API void* __memcpy_chk(void* dest, const void* src, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memcpy destination overflow\n");
    return std::memcpy(dest, src, size);
}

BIONIC_API void* __memmove_chk(void* dest, const void* src, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memmove destination overflow\n");
    return std::memmove(dest, src, size);
}

BIONIC_API void* __memset_chk(void* dest, int byte, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memset destination overflow\n");
    return std::memset(dest, byte, size);
}

BIONIC_API size_t __strlen_chk(const char* str, size_t capacity) {
    if (capacity == (std::numeric_limits<size_t>::max)()) return std::strlen(str);
    const auto* end = static_cast<const char*>(std::memchr(str, '\0', capacity));
    if (!end) fail("FORTIFY: strlen read past end of buffer\n");
    return static_cast<size_t>(end - str);
}

BIONIC_API int64_t __read_chk(int fd, void* buffer, size_t count, size_t capacity) {
    check_size(count, capacity, "FORTIFY: read destination overflow\n");
    return read(fd, buffer, count);
}

BIONIC_API int64_t __write_chk(int fd, const void* buffer, size_t count, size_t capacity) {
    check_size(count, capacity, "FORTIFY: write source overflow\n");
    return write(fd, buffer, count);
}

BIONIC_API int __open_2(const char* path, int flags) {
    check_open_flags(flags);
    return open(path, flags);
}

BIONIC_API int __openat_2(int fd, const char* path, int flags) {
    check_open_flags(flags);
    return openat(fd, path, flags);
}

}
