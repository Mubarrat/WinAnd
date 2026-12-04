#include "libc/stdlib.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/poll.h"
#include "libc/sys/select.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

namespace {

[[noreturn]] void fail(const char* message) {
    std::fputs(message, stderr);
    bionic_abort();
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

BIONIC_API int __poll_chk(pollfd* fds, nfds_t count, int timeout, size_t capacity) {
    check_size(count, capacity / sizeof(pollfd), "FORTIFY: poll descriptor array too small\n");
    return poll(fds, count, timeout);
}

BIONIC_API int64_t __sendto_chk(int fd, const void* buffer, size_t size, size_t capacity,
                               int flags, const struct bionic_sockaddr* address, bionic_socklen_t length) {
    check_size(size, capacity, "FORTIFY: sendto buffer too small\n");
    return bionic_sendto(fd, buffer, size, flags, address, length);
}

BIONIC_API uint32_t __umask_chk(uint32_t mask) {
    if (mask & ~0777u) fail("FORTIFY: umask called with invalid mask\n");
    return umask(mask);
}

BIONIC_API int __FD_ISSET_chk(int fd, const bionic_fd_set* set, size_t capacity) {
    if (fd < 0 || fd >= 1024 || !set || capacity < sizeof(*set))
        fail("FORTIFY: invalid FD_ISSET descriptor or set\n");
    return (set->bits[fd / 64] & (uint64_t{1} << (fd % 64))) != 0;
}

BIONIC_API void __FD_SET_chk(int fd, bionic_fd_set* set, size_t capacity) {
    if (fd < 0 || fd >= 1024 || !set || capacity < sizeof(*set))
        fail("FORTIFY: invalid FD_SET descriptor or set\n");
    set->bits[fd / 64] |= uint64_t{1} << (fd % 64);
}

[[noreturn]] BIONIC_API void __assert(const char* file, int line, const char* expression) {
    std::fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, expression);
    bionic_abort();
}

[[noreturn]] BIONIC_API void __assert2(const char* file, int line, const char* function,
                                     const char* expression) {
    std::fprintf(stderr, "%s:%d: %s: assertion failed: %s\n", file, line, function, expression);
    bionic_abort();
}

BIONIC_API void __stack_chk_fail() {
    fail("libc: stack corruption detected\n");
}

BIONIC_API void* __memcpy_chk(void* dest, const void* src, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memcpy destination overflow\n");
    return std::memcpy(dest, src, size);
}

BIONIC_API void* __mempcpy_chk(void* dest, const void* src, size_t size, size_t capacity) {
    check_size(size, (std::numeric_limits<int64_t>::max)(),
               "FORTIFY: mempcpy count exceeds SSIZE_MAX\n");
    check_size(size, capacity, "FORTIFY: mempcpy destination overflow\n");
    if (size == 0) return dest;
    std::memcpy(dest, src, size);
    return static_cast<char*>(dest) + size;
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

BIONIC_API size_t __fread_chk(void* buffer, size_t size, size_t count,
                             bionic_stream* stream, size_t capacity) {
    size_t bytes;
    if (!__builtin_mul_overflow(size, count, &bytes))
        check_size(bytes, capacity, "FORTIFY: fread destination overflow\n");
    return bionic_fread(buffer, size, count, stream);
}

BIONIC_API size_t __fwrite_chk(const void* buffer, size_t size, size_t count,
                              bionic_stream* stream, size_t capacity) {
    size_t bytes;
    if (!__builtin_mul_overflow(size, count, &bytes))
        check_size(bytes, capacity, "FORTIFY: fwrite source overflow\n");
    return bionic_fwrite(buffer, size, count, stream);
}

BIONIC_API int64_t __pread64_chk(int fd, void* buffer, size_t count, int64_t offset,
                                size_t capacity) {
    check_size(count, INT64_MAX, "FORTIFY: pread count exceeds SSIZE_MAX\n");
    check_size(count, capacity, "FORTIFY: pread destination overflow\n");
    return pread64(fd, buffer, count, offset);
}

BIONIC_API int64_t __pread_chk(int fd, void* buffer, size_t count, int64_t offset,
                              size_t capacity) {
    return __pread64_chk(fd, buffer, count, offset, capacity);
}

BIONIC_API int64_t __pwrite64_chk(int fd, const void* buffer, size_t count, int64_t offset,
                                 size_t capacity) {
    check_size(count, INT64_MAX, "FORTIFY: pwrite count exceeds SSIZE_MAX\n");
    check_size(count, capacity, "FORTIFY: pwrite source overflow\n");
    return pwrite64(fd, buffer, count, offset);
}

BIONIC_API int64_t __pwrite_chk(int fd, const void* buffer, size_t count, int64_t offset,
                               size_t capacity) {
    return __pwrite64_chk(fd, buffer, count, offset, capacity);
}

BIONIC_API char* __strchr_chk(const char* text, int ch, size_t capacity) {
    const auto byte = static_cast<char>(ch);
    for (size_t index = 0; index < capacity; ++index) {
        if (text[index] == byte) return const_cast<char*>(text + index);
        if (text[index] == '\0') return nullptr;
    }
    fail("FORTIFY: strchr read past end of buffer\n");
}

BIONIC_API char* __strrchr_chk(const char* text, int ch, size_t capacity) {
    const auto byte = static_cast<char>(ch);
    const char* last = nullptr;
    for (size_t index = 0; index < capacity; ++index) {
        if (text[index] == byte) last = text + index;
        if (text[index] == '\0') return const_cast<char*>(last);
    }
    fail("FORTIFY: strrchr read past end of buffer\n");
}

BIONIC_API char* __strcpy_chk(char* destination, const char* source, size_t capacity) {
    const size_t length = std::strlen(source) + 1;
    check_size(length, capacity, "FORTIFY: strcpy destination overflow\n");
    return static_cast<char*>(std::memcpy(destination, source, length));
}

BIONIC_API size_t __strlcpy_chk(char* destination, const char* source, size_t size,
                               size_t capacity) {
    check_size(size, capacity, "FORTIFY: strlcpy destination overflow\n");
    return strlcpy(destination, source, size);
}

BIONIC_API char* __strncpy_chk2(char* destination, const char* source, size_t count,
                              size_t destination_capacity, size_t source_capacity) {
    check_size(count, destination_capacity, "FORTIFY: strncpy destination overflow\n");
    for (size_t index = 0; index < count; ++index) {
        if (index >= source_capacity) fail("FORTIFY: strncpy source overflow\n");
        destination[index] = source[index];
        if (!destination[index]) {
            std::memset(destination + index + 1, 0, count - index - 1);
            break;
        }
    }
    return destination;
}

BIONIC_API int __open_2(const char* path, int flags) {
    check_open_flags(flags);
    return open(path, flags);
}

BIONIC_API size_t __strlcat_chk(char* destination, const char* source, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: strlcat destination overflow\n");
    return strlcat(destination, source, size);
}

BIONIC_API char* __strncpy_chk(char* destination, const char* source, size_t count, size_t capacity) {
    check_size(count, capacity, "FORTIFY: strncpy destination overflow\n");
    stpncpy(destination, source, count);
    return destination;
}

BIONIC_API char* __strcat_chk(char* destination, const char* source, size_t capacity) {
    const auto used = __strlen_chk(destination, capacity);
    const auto length = std::strlen(source) + 1;
    check_size(length, capacity - used, "FORTIFY: strcat destination overflow\n");
    std::memcpy(destination + used, source, length);
    return destination;
}

BIONIC_API char* __strncat_chk(char* destination, const char* source, size_t count, size_t capacity) {
    if (!count) return destination;
    const auto used = __strlen_chk(destination, capacity);
    const auto length = strnlen(source, count);
    check_size(length + 1, capacity - used, "FORTIFY: strncat destination overflow\n");
    std::memcpy(destination + used, source, length);
    destination[used + length] = '\0';
    return destination;
}

BIONIC_API char* __stpcpy_chk(char* destination, const char* source, size_t capacity) {
    const auto length = std::strlen(source);
    check_size(length + 1, capacity, "FORTIFY: stpcpy destination overflow\n");
    std::memcpy(destination, source, length + 1);
    return destination + length;
}

BIONIC_API char* __stpncpy_chk(char* destination, const char* source, size_t count, size_t capacity) {
    check_size(count, capacity, "FORTIFY: stpncpy destination overflow\n");
    return stpncpy(destination, source, count);
}

BIONIC_API void* __memchr_chk(const void* source, int value, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memchr source overflow\n");
    return const_cast<void*>(std::memchr(source, value, size));
}

BIONIC_API void* __memrchr_chk(const void* source, int value, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: memrchr source overflow\n");
    return memrchr(source, value, size);
}

BIONIC_API char* __fgets_chk(char* destination, int size, bionic_stream* stream, size_t capacity) {
    check_size(static_cast<size_t>(size), capacity, "FORTIFY: fgets destination overflow\n");
    return bionic_fgets(destination, size, stream);
}

BIONIC_API char* __getcwd_chk(char* destination, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: getcwd destination overflow\n");
    return getcwd(destination, size);
}

BIONIC_API int64_t __readlink_chk(const char* path, char* destination, size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: readlink destination overflow\n");
    return readlink(path, destination, size);
}

BIONIC_API int64_t __readlinkat_chk(int dirfd, const char* path, char* destination,
                                    size_t size, size_t capacity) {
    check_size(size, capacity, "FORTIFY: readlinkat destination overflow\n");
    return readlinkat(dirfd, path, destination, size);
}

BIONIC_API int __openat_2(int fd, const char* path, int flags) {
    check_open_flags(flags);
    return openat(fd, path, flags);
}

}
