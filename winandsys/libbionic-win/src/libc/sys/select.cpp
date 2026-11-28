#include "libc/sys/select.h"
#include "libc/poll.h"
#include "libc/errno.h"

#include <array>
#include <chrono>
#include <climits>

namespace {
bool includes(const bionic_fd_set* set, int fd) {
    return set && (set->bits[fd / 64] & (uint64_t{1} << (fd % 64)));
}
}

int bionic_select(int count, bionic_fd_set* read_set, bionic_fd_set* write_set,
                  bionic_fd_set* except_set, bionic_timeval* timeout) {
    if (count < 0 || count > 1024 ||
        (timeout && (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1000000))) {
        errno = 22;
        return -1;
    }
    const auto start = std::chrono::steady_clock::now();
    int milliseconds = -1;
    if (timeout) {
        const int64_t subsecond = (timeout->tv_usec + 999) / 1000;
        milliseconds = timeout->tv_sec > (INT_MAX - subsecond) / 1000 ?
            INT_MAX : static_cast<int>(timeout->tv_sec * 1000 + subsecond);
    }
    std::array<pollfd, 1024> descriptors;
    unsigned used = 0;
    for (int fd = 0; fd < count; ++fd) {
        short events = 0;
        if (includes(read_set, fd)) events |= POLLIN;
        if (includes(write_set, fd)) events |= POLLOUT;
        if (includes(except_set, fd)) events |= POLLPRI;
        if (events) descriptors[used++] = {fd, events, 0};
    }
    const int status = poll(descriptors.data(), used, milliseconds);
    if (timeout) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
        timeout->tv_sec -= elapsed / 1000000;
        timeout->tv_usec -= elapsed % 1000000;
        if (timeout->tv_usec < 0) { --timeout->tv_sec; timeout->tv_usec += 1000000; }
        if (timeout->tv_sec < 0 || (status == 0 && milliseconds != INT_MAX)) *timeout = {};
    }
    if (status < 0) return -1;
    for (unsigned index = 0; index < used; ++index) {
        if (descriptors[index].revents & POLLNVAL) { errno = 9; return -1; }
    }
    if (read_set) *read_set = {};
    if (write_set) *write_set = {};
    if (except_set) *except_set = {};
    int ready = 0;
    for (unsigned index = 0; index < used; ++index) {
        const auto& descriptor = descriptors[index];
        const auto mark = [&](bionic_fd_set* set, short requested, short result) {
            if (!set || !(descriptor.events & requested) || !(descriptor.revents & result)) return;
            set->bits[descriptor.fd / 64] |= uint64_t{1} << (descriptor.fd % 64);
            ++ready;
        };
        mark(read_set, POLLIN, POLLIN | POLLERR | POLLHUP);
        mark(write_set, POLLOUT, POLLOUT | POLLERR);
        mark(except_set, POLLPRI, POLLPRI);
    }
    return ready;
}
