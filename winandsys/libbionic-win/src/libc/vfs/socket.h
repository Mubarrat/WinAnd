#pragma once

#include <cstdint>
#include <cstddef>
#include <array>
#include <memory>
#include <mutex>

namespace bionic::vfs {

struct Socket {
    explicit Socket(uintptr_t value, bool fixed_224_byte_records = false)
        : value(value), fixed_224_byte_records(fixed_224_byte_records) {}
    ~Socket();
    const uintptr_t value;
    const bool fixed_224_byte_records;
    mutable std::mutex receive_mutex;
    mutable std::array<std::byte, 224> receive_record{};
    mutable size_t receive_record_bytes{};
};

int install_socket(std::shared_ptr<Socket> socket, int flags);
std::shared_ptr<Socket> lookup_socket(int fd);
short socket_poll(const Socket& socket, short requested);
int64_t socket_send(const Socket& socket, const void* buffer, size_t length, int flags);
int64_t socket_receive(const Socket& socket, void* buffer, size_t length, int flags);

} // namespace bionic::vfs
