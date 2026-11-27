#pragma once

#include <cstdint>
#include <cstddef>
#include <memory>

namespace bionic::vfs {

struct Socket {
    explicit Socket(uintptr_t value) : value(value) {}
    ~Socket();
    const uintptr_t value;
};

int install_socket(std::shared_ptr<Socket> socket, int flags);
std::shared_ptr<Socket> lookup_socket(int fd);
short socket_poll(const Socket& socket, short requested);
int64_t socket_send(const Socket& socket, const void* buffer, size_t length, int flags);
int64_t socket_receive(const Socket& socket, void* buffer, size_t length, int flags);

} // namespace bionic::vfs
