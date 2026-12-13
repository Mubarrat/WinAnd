#include <WinSock2.h>
#include <WS2tcpip.h>
#include <afunix.h>
#include <iphlpapi.h>
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>
#include "libc/arpa/inet.h"

#include "libc/sys/socket.h"
#include "libc/netdb.h"
#undef getnameinfo
#define WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#include "libc/net/if.h"
#undef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#include "libc/bionic_config.h"
#include "libc/sys/random.h"
#include "libc/unistd.h"
#include "libc/malloc.h"
#include "libc/vfs/socket.h"
#include "libc/errno.h"
#include "winand/binder_transport.h"

extern "C" const IN6_ADDR bionic_in6addr_any{};
static_assert(sizeof(bionic_in6addr_any) == 16);

namespace {

using bionic::vfs::Socket;

static_assert(sizeof(iovec) == 16 && offsetof(iovec, iov_len) == 8);
static_assert(sizeof(bionic_msghdr) == 56 && alignof(bionic_msghdr) == 8);
static_assert(offsetof(bionic_msghdr, msg_iov) == 16);
static_assert(offsetof(bionic_msghdr, msg_control) == 32);
static_assert(offsetof(bionic_msghdr, msg_flags) == 48);

int fail(int error) {
    errno = error;
    return -1;
}

int socket_error(int error) {
    switch (error) {
    case WSAEINTR: return 4;
    case WSAEBADF: return 9;
    case WSAEACCES: return 13;
    case WSAEFAULT: return 14;
    case WSAEINVAL: return 22;
    case WSAEMFILE: return 24;
    case WSAEWOULDBLOCK: return 11;
    case WSAEINPROGRESS: return 115;
    case WSAEALREADY: return 114;
    case WSAENOTSOCK: return 88;
    case WSAEDESTADDRREQ: return 89;
    case WSAEMSGSIZE: return 90;
    case WSAEPROTOTYPE: return 91;
    case WSAENOPROTOOPT: return 92;
    case WSAEPROTONOSUPPORT: return 93;
    case WSAESOCKTNOSUPPORT: return 94;
    case WSAEOPNOTSUPP: return 95;
    case WSAEAFNOSUPPORT: return 97;
    case WSAEADDRINUSE: return 98;
    case WSAEADDRNOTAVAIL: return 99;
    case WSAENETDOWN: return 100;
    case WSAENETUNREACH: return 101;
    case WSAENETRESET: return 102;
    case WSAECONNABORTED: return 103;
    case WSAECONNRESET: return 104;
    case WSAENOBUFS: return 105;
    case WSAEISCONN: return 106;
    case WSAENOTCONN: return 107;
    case WSAESHUTDOWN: return 32;
    case WSAETIMEDOUT: return 110;
    case WSAECONNREFUSED: return 111;
    case WSAEHOSTUNREACH: return 113;
    default: return 5;
    }
}

int result(int status) {
    return status == SOCKET_ERROR ? fail(socket_error(WSAGetLastError())) : status;
}

int translate_domain(int domain) {
    if (domain == BIONIC_AF_INET) return AF_INET;
    if (domain == BIONIC_AF_INET6) return AF_INET6;
    return AF_UNSPEC;
}

int winsock_startup() {
    static const int status = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    return status;
}

int address_error(int status) {
    switch (status) {
    case WSAHOST_NOT_FOUND: return 8;
    case WSATRY_AGAIN: return 2;
    case WSANO_RECOVERY: return 4;
    case WSANO_DATA: return 7;
    case WSAEINVAL: return 3;
    case WSAEAFNOSUPPORT: return 5;
    case WSA_NOT_ENOUGH_MEMORY: return 6;
    case WSATYPE_NOT_FOUND: return 9;
    case WSAESOCKTNOSUPPORT: return 10;
    default:
        errno = socket_error(status);
        return 11;
    }
}

bool address_is_loopback(const sockaddr_storage& native) {
    if (native.ss_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(&native);
        const uint32_t host = ntohl(sin->sin_addr.S_un.S_addr);
        return (host >> 24) == 127;
    }
    if (native.ss_family == AF_INET6) {
        const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(&native);
        bool loopback = true;
        for (int i = 0; i < 15; ++i) loopback = loopback && sin6->sin6_addr.u.Byte[i] == 0;
        return loopback && sin6->sin6_addr.u.Byte[15] == 1;
    }
    return false;
}

bool network_exposure_denied(const sockaddr_storage& native) {
    const auto exposure = bionic::exposure_config();
    const bool loopback = address_is_loopback(native);
    if (loopback && !exposure.net_loopback) {
        fail(13); // EACCES
        return true;
    }
    if (!loopback && !exposure.net_lan) {
        // Wildcard bind addresses (0.0.0.0/::) name all interfaces; treat a
        // wildcard connect target as LAN traffic for gating purposes.
        fail(13);
        return true;
    }
    return false;
}

bool input_address(const bionic_sockaddr* address, bionic_socklen_t length,
                   sockaddr_storage& native, int& native_length) {
    if (!address || length < sizeof(uint16_t)) {
        fail(address ? 22 : 14);
        return false;
    }
    uint16_t family;
    std::memcpy(&family, address, sizeof(family));
    const int domain = translate_domain(family);
    if (domain == AF_UNSPEC) {
        fail(97);
        return false;
    }
    native_length = domain == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
    if (length < static_cast<unsigned>(native_length)) {
        fail(22);
        return false;
    }
    std::memcpy(&native, address, native_length);
    native.ss_family = static_cast<ADDRESS_FAMILY>(domain);
    return true;
}

bool input_address_checked(const bionic_sockaddr* address, bionic_socklen_t length,
                           sockaddr_storage& native, int& native_length) {
    if (!input_address(address, length, native, native_length)) return false;
    return !network_exposure_denied(native);
}

void output_address(sockaddr_storage& native, int native_length, bionic_sockaddr* address,
                    bionic_socklen_t* length) {
    if (native.ss_family == AF_UNIX) {
        // Socket-pair endpoints are unnamed in the guest namespace.
        native.ss_family = BIONIC_AF_UNIX;
        native_length = sizeof(uint16_t);
    } else {
        native.ss_family = native.ss_family == AF_INET6 ? BIONIC_AF_INET6 : BIONIC_AF_INET;
    }
    const auto actual = static_cast<bionic_socklen_t>(native_length);
    std::memcpy(address, &native, (std::min)(actual, *length));
    *length = actual;
}

int adopt_socket(SOCKET native, int flags, bool fixed_224_byte_records = false,
                 int guest_type = -1, bool guest_unix_domain = false) {
    u_long nonblocking = (flags & BIONIC_SOCK_NONBLOCK) != 0;
    if (ioctlsocket(native, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(native);
        return fail(socket_error(error));
    }
    try {
        return bionic::vfs::install_socket(
            std::make_shared<Socket>(native, fixed_224_byte_records,
                                     guest_type, guest_unix_domain), flags);
    } catch (const std::bad_alloc&) {
        closesocket(native);
        return fail(12);
    }
}

bool create_loopback_datagram_pair(SOCKET& first, SOCKET& second) {
    struct NativeSocket {
        SOCKET value = INVALID_SOCKET;
        ~NativeSocket() { if (value != INVALID_SOCKET) closesocket(value); }
        SOCKET release() { const auto saved = value; value = INVALID_SOCKET; return saved; }
    } left, right;
    constexpr DWORD socket_flags = WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT;
    left.value = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, socket_flags);
    right.value = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, socket_flags);
    if (left.value == INVALID_SOCKET || right.value == INVALID_SOCKET) return false;

    sockaddr_in left_address{};
    left_address.sin_family = AF_INET;
    left_address.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    left_address.sin_port = 0;
    if (bind(left.value, reinterpret_cast<const sockaddr*>(&left_address),
             sizeof(left_address)) == SOCKET_ERROR) return false;
    int left_length = sizeof(left_address);
    if (getsockname(left.value, reinterpret_cast<sockaddr*>(&left_address),
                    &left_length) == SOCKET_ERROR) return false;

    sockaddr_in right_address{};
    right_address.sin_family = AF_INET;
    right_address.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    right_address.sin_port = 0;
    if (bind(right.value, reinterpret_cast<const sockaddr*>(&right_address),
             sizeof(right_address)) == SOCKET_ERROR) return false;
    int right_length = sizeof(right_address);
    if (getsockname(right.value, reinterpret_cast<sockaddr*>(&right_address),
                    &right_length) == SOCKET_ERROR) return false;

    if (connect(left.value, reinterpret_cast<const sockaddr*>(&right_address),
                sizeof(right_address)) == SOCKET_ERROR ||
        connect(right.value, reinterpret_cast<const sockaddr*>(&left_address),
                sizeof(left_address)) == SOCKET_ERROR) return false;
    first = left.release();
    second = right.release();
    return true;
}

int socket_name(int fd, bionic_sockaddr* address, bionic_socklen_t* length, bool peer) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!address || !length) return fail(14);
    if (socket->guest_unix_domain) {
        sockaddr_storage native{};
        native.ss_family = AF_UNIX;
        output_address(native, sizeof(uint16_t), address, length);
        return 0;
    }
    sockaddr_storage native{};
    int size = sizeof(native);
    const int status = peer ? getpeername(socket->value, reinterpret_cast<sockaddr*>(&native), &size)
                            : getsockname(socket->value, reinterpret_cast<sockaddr*>(&native), &size);
    if (status == SOCKET_ERROR) return fail(socket_error(WSAGetLastError()));
    output_address(native, size, address, length);
    return 0;
}

bool socket_option(int level, int option, int& native_level, int& native_option) {
    if (level == BIONIC_SOL_SOCKET) {
        native_level = SOL_SOCKET;
        switch (option) {
        case BIONIC_SO_REUSEADDR: native_option = SO_REUSEADDR; return true;
        case BIONIC_SO_TYPE: native_option = SO_TYPE; return true;
        case BIONIC_SO_ERROR: native_option = SO_ERROR; return true;
        case BIONIC_SO_BROADCAST: native_option = SO_BROADCAST; return true;
        case BIONIC_SO_SNDBUF: native_option = SO_SNDBUF; return true;
        case BIONIC_SO_RCVBUF: native_option = SO_RCVBUF; return true;
        case BIONIC_SO_KEEPALIVE: native_option = SO_KEEPALIVE; return true;
        case BIONIC_SO_ACCEPTCONN: native_option = SO_ACCEPTCONN; return true;
        }
    } else if (level == IPPROTO_TCP && option == 1) {
        native_level = IPPROTO_TCP;
        native_option = TCP_NODELAY;
        return true;
    } else if (level == IPPROTO_IPV6 && option == 26) {
        native_level = IPPROTO_IPV6;
        native_option = IPV6_V6ONLY;
        return true;
    }
    return false;
}

constexpr int guest_send_flags = 0x4000 | MSG_OOB | MSG_DONTROUTE;
constexpr int guest_receive_flags = MSG_OOB | MSG_PEEK | 0x100;
constexpr int guest_msg_dontwait = 0x40;

int receive_flags(int flags) {
    return (flags & (MSG_OOB | MSG_PEEK)) | (flags & 0x100 ? MSG_WAITALL : 0);
}

int receive_result(int status, int capacity) {
    if (status != SOCKET_ERROR) return status;
    const int error = WSAGetLastError();
    // WinSock reports truncation as an error after copying the datagram prefix.
    return error == WSAEMSGSIZE ? capacity : fail(socket_error(error));
}

struct MessageBuffers {
    std::vector<WSABUF> buffers;
    DWORD capacity = 0;
    char unused = 0;

    bool load(const bionic_msghdr& message) {
        constexpr size_t max_iov = 1024;
        constexpr size_t max_bytes = 0x7ffff000;
        if (message.msg_iovlen > max_iov) {
            fail(90);
            return false;
        }
        if (message.msg_iovlen && !message.msg_iov) {
            fail(14);
            return false;
        }
        buffers.reserve(message.msg_iovlen ? message.msg_iovlen : 1);
        for (size_t i = 0; i < message.msg_iovlen; ++i) {
            const auto& buffer = message.msg_iov[i];
            if (!buffer.iov_base && buffer.iov_len) {
                fail(14);
                return false;
            }
            const auto copied = static_cast<ULONG>((std::min)(buffer.iov_len,
                                                              max_bytes - capacity));
            if (copied) buffers.push_back({copied, static_cast<char*>(buffer.iov_base)});
            capacity += copied;
            if (capacity == max_bytes) break;
        }
        if (buffers.empty()) buffers.push_back({0, &unused});
        return true;
    }

    DWORD count() const { return static_cast<DWORD>(buffers.size()); }
};

} // namespace

namespace bionic::vfs {

Socket::~Socket() {
    closesocket(value);
}

int64_t socket_send(const Socket& socket, const void* buffer, size_t length, int flags) {
    // Linux MSG_NOSIGNAL needs no WinSock action. OOB and DONTROUTE share the same bits.
    if (flags & ~guest_send_flags) return fail(95);
    if (!buffer && length) return fail(14);
    return result(send(socket.value, static_cast<const char*>(buffer),
                       static_cast<int>((std::min)(length, size_t{INT_MAX})),
                       flags & (MSG_OOB | MSG_DONTROUTE)));
}

int64_t socket_receive(const Socket& socket, void* buffer, size_t length, int flags) {
    const int supported_flags = guest_receive_flags |
        (socket.fixed_224_byte_records ? guest_msg_dontwait : 0);
    if (flags & ~supported_flags) return fail(95);
    if (!buffer && length) return fail(14);
    const int capacity = static_cast<int>((std::min)(length, size_t{INT_MAX}));
    if (socket.fixed_224_byte_records) {
        flags &= ~guest_msg_dontwait; // Imported display-event sockets are already nonblocking.
        if (capacity < static_cast<int>(socket.receive_record.size())) return fail(90);
        if (flags & MSG_PEEK) return fail(95);
        std::lock_guard lock(socket.receive_mutex);
        while (socket.receive_record_bytes < socket.receive_record.size()) {
            const int remaining = static_cast<int>(socket.receive_record.size() -
                socket.receive_record_bytes);
            const int received = recv(socket.value,
                reinterpret_cast<char*>(socket.receive_record.data()) + socket.receive_record_bytes,
                remaining, receive_flags(flags));
            if (received == SOCKET_ERROR) return receive_result(received, remaining);
            if (received == 0) {
                if (socket.receive_record_bytes == 0) return 0;
                return fail(5);
            }
            socket.receive_record_bytes += static_cast<size_t>(received);
        }
        std::memcpy(buffer, socket.receive_record.data(), socket.receive_record.size());
        socket.receive_record_bytes = 0;
        return static_cast<int64_t>(socket.receive_record.size());
    }
    char unused;
    return receive_result(recv(socket.value, buffer ? static_cast<char*>(buffer) : &unused,
                               capacity, receive_flags(flags)), capacity);
}

short socket_poll(const Socket& socket, short requested) {
    constexpr short read_bits = 0x001 | 0x040;
    constexpr short write_bits = 0x004 | 0x100;
    WSAPOLLFD item{socket.value, 0, 0};
    if (requested & read_bits) item.events |= POLLRDNORM;
    if (requested & write_bits) item.events |= POLLWRNORM;
    if (requested & 0x002) item.events |= POLLPRI;
    if (WSAPoll(&item, 1, 0) == SOCKET_ERROR) return 0x008;
    short ready = 0;
    if (item.revents & POLLRDNORM) ready |= requested & read_bits;
    if (item.revents & POLLWRNORM) ready |= requested & write_bits;
    if (item.revents & POLLPRI) ready |= 0x002;
    if (item.revents & POLLERR) ready |= 0x008;
    if (item.revents & POLLHUP) ready |= 0x010;
    if (item.revents & POLLNVAL) ready |= 0x020;
    return ready;
}

int socket_set_nonblocking(const Socket& socket, bool enabled) {
    u_long mode = enabled ? 1UL : 0UL;
    if (ioctlsocket(static_cast<SOCKET>(socket.value), FIONBIO, &mode) == SOCKET_ERROR)
        return fail(socket_error(WSAGetLastError()));
    return 0;
}

} // namespace bionic::vfs

int bionic_socket(int domain, int type, int protocol) {
    const int startup = winsock_startup();
    if (startup != 0) return fail(socket_error(startup));
    const int native_domain = translate_domain(domain);
    if (native_domain == AF_UNSPEC) return fail(97);
    const int flags = type & (BIONIC_SOCK_CLOEXEC | BIONIC_SOCK_NONBLOCK);
    const int socket_type = type & ~flags;
    if (socket_type != BIONIC_SOCK_STREAM && socket_type != BIONIC_SOCK_DGRAM &&
        socket_type != BIONIC_SOCK_SEQPACKET) return fail(94);
    // Use an overlapped-capable handle even for blocking guest sockets.
    // A synchronous Windows handle can serialize send behind a pending recv.
    const SOCKET native = WSASocketW(native_domain, socket_type, protocol, nullptr, 0,
                                    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (native == INVALID_SOCKET) return fail(socket_error(WSAGetLastError()));
    return adopt_socket(native, flags);
}

int bionic_socketpair(int domain, int type, int protocol, int fds[2]) {
    if (!fds) return fail(14);
    if (domain != BIONIC_AF_UNIX) return fail(97);
    if (protocol != 0) return fail(93);
    const int flags = type & (BIONIC_SOCK_CLOEXEC | BIONIC_SOCK_NONBLOCK);
    const int socket_type = type & ~flags;
    if (socket_type != BIONIC_SOCK_STREAM && socket_type != BIONIC_SOCK_SEQPACKET)
        return fail(94);
    const int startup = winsock_startup();
    if (startup) return fail(socket_error(startup));

    if (socket_type == BIONIC_SOCK_SEQPACKET) {
        SOCKET first_native = INVALID_SOCKET;
        SOCKET second_native = INVALID_SOCKET;
        if (!create_loopback_datagram_pair(first_native, second_native))
            return fail(socket_error(WSAGetLastError()));
        const int first = adopt_socket(first_native, flags, false,
                                       BIONIC_SOCK_SEQPACKET, true);
        if (first < 0) {
            closesocket(second_native);
            return -1;
        }
        const int second = adopt_socket(second_native, flags, false,
                                        BIONIC_SOCK_SEQPACKET, true);
        if (second < 0) {
            const int error = errno;
            close(first);
            return fail(error);
        }
        fds[0] = first;
        fds[1] = second;
        return 0;
    }

    struct NativeSocket {
        SOCKET value = INVALID_SOCKET;
        ~NativeSocket() { if (value != INVALID_SOCKET) closesocket(value); }
        SOCKET release() { const auto saved = value; value = INVALID_SOCKET; return saved; }
    };
    struct Endpoint {
        wchar_t path[MAX_PATH]{};
        bool bound = false;
        ~Endpoint() { if (bound) DeleteFileW(path); }
    } endpoint;
    const DWORD directory = GetTempPathW(ARRAYSIZE(endpoint.path), endpoint.path);
    if (!directory) return fail(5);
    if (directory >= ARRAYSIZE(endpoint.path) - 29) return fail(36);
    uint64_t token{};
    if (getrandom(&token, sizeof(token), 0) != sizeof(token)) return -1;
    swprintf_s(endpoint.path + directory, ARRAYSIZE(endpoint.path) - directory,
               L"wan-%016llx.sock", static_cast<unsigned long long>(token));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, endpoint.path, -1,
        address.sun_path, sizeof(address.sun_path), nullptr, nullptr);
    if (!length) return fail(36);
    const auto* native_address = reinterpret_cast<const sockaddr*>(&address);
    const int address_size = static_cast<int>(offsetof(sockaddr_un, sun_path)) + length;
    const auto open_socket = [socket_type] {
        return WSASocketW(AF_UNIX, socket_type, 0, nullptr, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    };
    NativeSocket listener{open_socket()};
    if (listener.value == INVALID_SOCKET || bind(listener.value, native_address, address_size) == SOCKET_ERROR)
        return fail(socket_error(WSAGetLastError()));
    endpoint.bound = true;
    if (listen(listener.value, 1) == SOCKET_ERROR) return fail(socket_error(WSAGetLastError()));
    NativeSocket client{open_socket()};
    if (client.value == INVALID_SOCKET || connect(client.value, native_address, address_size) == SOCKET_ERROR)
        return fail(socket_error(WSAGetLastError()));
    NativeSocket server{accept(listener.value, nullptr, nullptr)};
    if (server.value == INVALID_SOCKET) return fail(socket_error(WSAGetLastError()));
    if (!SetHandleInformation(reinterpret_cast<HANDLE>(server.value), HANDLE_FLAG_INHERIT, 0))
        return fail(5);
    const int first = adopt_socket(client.release(), flags);
    if (first < 0) return -1;
    const int second = adopt_socket(server.release(), flags);
    if (second < 0) {
        const int error = errno;
        close(first);
        return fail(error);
    }
    fds[0] = first;
    fds[1] = second;
    return 0;
}

int bionic_socket_import_protocol_info(const void* protocol_info, size_t size,
                                       uint32_t transport_flags) {
    if (!protocol_info || size != sizeof(WSAPROTOCOL_INFOW)) return fail(22);
    if (transport_flags & ~winand::ipc::binder_transport_fd_fixed_224_byte_records)
        return fail(22);
    const int startup = winsock_startup();
    if (startup != 0) return fail(socket_error(startup));
    WSAPROTOCOL_INFOW info{};
    std::memcpy(&info, protocol_info, sizeof(info));
    const SOCKET native = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
        FROM_PROTOCOL_INFO, &info, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (native == INVALID_SOCKET) return fail(socket_error(WSAGetLastError()));
    return adopt_socket(native, BIONIC_SOCK_NONBLOCK | BIONIC_SOCK_CLOEXEC,
        (transport_flags & winand::ipc::binder_transport_fd_fixed_224_byte_records) != 0);
}

void bionic_freeaddrinfo(bionic_addrinfo* entry) {
    while (entry) {
        auto* next = entry->ai_next;
        bionic_free(entry);
        entry = next;
    }
}

const char* bionic_gai_strerror(int error) {
    static constexpr const char* messages[] = {"Success", "Address family for hostname not supported",
        "Temporary failure in name resolution", "Invalid address flags", "Non-recoverable name resolution failure",
        "Address family not supported", "Memory allocation failure", "No address associated with hostname",
        "Name or service not known", "Service not supported for socket type", "Socket type not supported",
        "System error", "Invalid hints", "Unknown protocol", "Argument buffer overflow"};
    return error >= 0 && error < 15 ? messages[error] : "Unknown address resolution error";
}

unsigned bionic_if_nametoindex(const char* name) {
    if (!name) {
        errno = 14;
        return 0;
    }
    const auto index = ::if_nametoindex(std::strcmp(name, "lo") == 0 ? "loopback_0" : name);
    if (index) return index;

    if (name[0] == 'i' && name[1] == 'f' && name[2]) {
        unsigned parsed = 0;
        for (const char* digit = name + 2; *digit; ++digit) {
            if (*digit < '0' || *digit > '9' ||
                parsed > (UINT_MAX - static_cast<unsigned>(*digit - '0')) / 10) {
                errno = 19;
                return 0;
            }
            parsed = parsed * 10 + static_cast<unsigned>(*digit - '0');
        }
        char native_name[256]{};
        if (parsed && ::if_indextoname(parsed, native_name) &&
            std::strlen(native_name) >= BIONIC_IF_NAMESIZE)
            return parsed;
    }
    errno = 19;
    return 0;
}

char* bionic_if_indextoname(unsigned index, char* name) {
    if (!name) {
        errno = 14;
        return nullptr;
    }
    char native_name[256]{};
    if (!index || !::if_indextoname(index, native_name)) {
        errno = 19;
        return nullptr;
    }
    if (std::strcmp(native_name, "loopback_0") == 0) {
        std::memcpy(name, "lo", 3);
        return name;
    }
    const size_t length = std::strlen(native_name);
    if (length >= BIONIC_IF_NAMESIZE) {
        const int written = std::snprintf(name, BIONIC_IF_NAMESIZE, "if%u", index);
        if (written < 0 || written >= BIONIC_IF_NAMESIZE) {
            errno = 19;
            return nullptr;
        }
    } else {
        std::memcpy(name, native_name, length + 1);
    }
    return name;
}

int bionic_inet_pton(int family, const char* text, void* address) {
    if (family != BIONIC_AF_INET && family != BIONIC_AF_INET6) return fail(97);
    if (!text || !address) return fail(14);
    const int status = InetPtonA(family == BIONIC_AF_INET ? AF_INET : AF_INET6, text, address);
    return status < 0 ? fail(socket_error(WSAGetLastError())) : status;
}

const char* bionic_inet_ntop(int family, const void* address, char* text, bionic_socklen_t capacity) {
    if (family != BIONIC_AF_INET && family != BIONIC_AF_INET6) { fail(97); return nullptr; }
    if (!text || !address) { fail(14); return nullptr; }
    char formatted[INET6_ADDRSTRLEN];
    if (!InetNtopA(family == BIONIC_AF_INET ? AF_INET : AF_INET6, address, formatted, sizeof(formatted))) {
        fail(socket_error(WSAGetLastError()));
        return nullptr;
    }
    const auto length = std::strlen(formatted) + 1;
    if (length > capacity) { fail(28); return nullptr; }
    std::memcpy(text, formatted, length);
    return text;
}

char* bionic_inet_ntoa(bionic_in_addr address) {
    thread_local char text[INET_ADDRSTRLEN];
    return bionic_inet_ntop(BIONIC_AF_INET, &address, text, sizeof(text)) ? text : nullptr;
}

uint32_t bionic_inet_addr(const char* text) {
    bionic_in_addr address{};
    return bionic_inet_aton(text, &address) ? address.s_addr : UINT32_MAX;
}

bionic_hostent* bionic_gethostbyname(const char* name) {
    if (!name || winsock_startup()) return nullptr;
    auto* host = ::gethostbyname(name);
    if (!host) return nullptr;
    thread_local bionic_hostent result;
    result = {host->h_name, host->h_aliases, host->h_addrtype, host->h_length, host->h_addr_list};
    return &result;
}

bionic_protoent* bionic_getprotobyname(const char* name) {
    if (!name || winsock_startup()) return nullptr;
    auto* protocol = ::getprotobyname(name);
    if (!protocol) return nullptr;
    thread_local bionic_protoent result;
    result = {protocol->p_name, protocol->p_aliases, protocol->p_proto};
    return &result;
}

int bionic_inet_aton(const char* text, bionic_in_addr* address) {
    if (!text) return 0;
    uint32_t prefix = 0;
    for (unsigned part = 0; part < 4; ++part) {
        if (*text < '0' || *text > '9') return 0;
        const char* next = text;
        unsigned base = 10;
        if (*next == '0') {
            base = 8;
            if (next[1] == 'x' || next[1] == 'X') { base = 16; next += 2; }
        }
        const char* digits = next;
        uint32_t value = 0;
        for (;; ++next) {
            const unsigned char ch = *next;
            const unsigned digit = ch >= '0' && ch <= '9' ? ch - '0'
                : (ch | 32) >= 'a' && (ch | 32) <= 'f' ? (ch | 32) - 'a' + 10 : 16;
            if (digit >= base) break;
            if (value > (UINT32_MAX - digit) / base) return 0;
            value = value * base + digit;
        }
        if (next == digits) return 0;
        if (*next == '.') {
            if (part == 3 || value > 255) return 0;
            prefix = (prefix << 8) | value;
            text = next + 1;
            continue;
        }
        while (*next == ' ' || (*next >= '\t' && *next <= '\r')) ++next;
        if (*next || (part && value > (UINT32_MAX >> (part * 8)))) return 0;
        const uint32_t result = part ? (prefix << ((4 - part) * 8)) | value : value;
        if (address) address->s_addr = htonl(result);
        return 1;
    }
    return 0;
}

int bionic_getaddrinfo(const char* node, const char* service,
                       const bionic_addrinfo* hints, bionic_addrinfo** output) {
    static_assert(sizeof(bionic_addrinfo) == 48 && offsetof(bionic_addrinfo, ai_addr) == 32);
    *output = nullptr;
    if (!node && !service) return 8;
    const auto startup = winsock_startup();
    if (startup) return address_error(startup);
    addrinfo native{};
    if (hints) {
        struct Flag { int guest; int host; };
        constexpr Flag flags[] = {{BIONIC_AI_PASSIVE, AI_PASSIVE}, {BIONIC_AI_CANONNAME, AI_CANONNAME},
            {BIONIC_AI_NUMERICHOST, AI_NUMERICHOST}, {BIONIC_AI_NUMERICSERV, AI_NUMERICSERV},
            {BIONIC_AI_ALL, AI_ALL}, {BIONIC_AI_ADDRCONFIG, AI_ADDRCONFIG},
            {BIONIC_AI_V4MAPPED, AI_V4MAPPED}};
        int accepted = 0;
        for (const auto& flag : flags) {
            accepted |= flag.guest;
            if (hints->ai_flags & flag.guest) native.ai_flags |= flag.host;
        }
        if (hints->ai_flags & ~accepted) return 3;
        if (hints->ai_addrlen || hints->ai_addr || hints->ai_canonname || hints->ai_next) return 12;
        native.ai_family = translate_domain(hints->ai_family);
        if (hints->ai_family && native.ai_family == AF_UNSPEC) return 5;
        if (hints->ai_socktype && hints->ai_socktype != SOCK_STREAM &&
            hints->ai_socktype != SOCK_DGRAM && hints->ai_socktype != SOCK_RAW) return 10;
        native.ai_socktype = hints->ai_socktype;
        native.ai_protocol = hints->ai_protocol;
    }
    addrinfo* addresses = nullptr;
    const int status = getaddrinfo(node, service, &native, &addresses);
    if (status) return address_error(status);

    auto** tail = output;
    for (const auto* item = addresses; item; item = item->ai_next) {
        if (!item->ai_addr || item->ai_addrlen > sizeof(sockaddr_storage) ||
            (item->ai_family != AF_INET && item->ai_family != AF_INET6)) continue;
        const size_t name_size = item->ai_canonname ? std::strlen(item->ai_canonname) + 1 : 0;
        auto* entry = static_cast<bionic_addrinfo*>(
            bionic_malloc(sizeof(bionic_addrinfo) + item->ai_addrlen + name_size));
        if (!entry) {
            freeaddrinfo(addresses);
            bionic_freeaddrinfo(*output);
            *output = nullptr;
            return 6;
        }
        auto* address = reinterpret_cast<bionic_sockaddr*>(entry + 1);
        const int family = item->ai_family == AF_INET6 ? BIONIC_AF_INET6 : BIONIC_AF_INET;
        const auto length = static_cast<bionic_socklen_t>(item->ai_addrlen);
        std::memcpy(address, item->ai_addr, length);
        address->sa_family = static_cast<uint16_t>(family);
        char* canonical = name_size ? reinterpret_cast<char*>(address) + length : nullptr;
        if (canonical) std::memcpy(canonical, item->ai_canonname, name_size);
        *entry = {hints ? hints->ai_flags : 0, family, item->ai_socktype, item->ai_protocol,
                  length, canonical, address, nullptr};
        *tail = entry;
        tail = &entry->ai_next;
    }
    freeaddrinfo(addresses);
    return *output ? 0 : 7;
}

int bionic_getnameinfo(const bionic_sockaddr* address, bionic_socklen_t address_length,
                       char* host, bionic_socklen_t host_length, char* service,
                       bionic_socklen_t service_length, int flags) {
    constexpr int accepted = BIONIC_NI_NOFQDN | BIONIC_NI_NUMERICHOST |
        BIONIC_NI_NAMEREQD | BIONIC_NI_NUMERICSERV | BIONIC_NI_DGRAM;
    if (flags & ~accepted) return 3;
    if ((!host && host_length) || (!service && service_length)) {
        errno = 14;
        return 11;
    }
    sockaddr_storage native{};
    int native_length = 0;
    if (!input_address(address, address_length, native, native_length)) return 11;
    const int startup = winsock_startup();
    if (startup) return address_error(startup);
    const int status = ::getnameinfo(reinterpret_cast<const sockaddr*>(&native), native_length,
        host, host_length, service, service_length, flags);
    return status ? address_error(status) : 0;
}

int android_getaddrinfofornet(const char* node, const char* service,
                             const bionic_addrinfo* hints, unsigned netid,
                             unsigned mark, bionic_addrinfo** output) {
    if (netid || mark) {
        *output = nullptr;
        errno = 95;
        return 11; // Android EAI_SYSTEM.
    }
    return bionic_getaddrinfo(node, service, hints, output);
}

bionic_cmsghdr* __cmsg_nxthdr(bionic_msghdr* message, bionic_cmsghdr* current) {
    if (!message || !message->msg_control || !current) return nullptr;
    constexpr size_t header = sizeof(bionic_cmsghdr);
    constexpr size_t mask = alignof(bionic_cmsghdr) - 1;
    const auto start = reinterpret_cast<uintptr_t>(message->msg_control);
    const auto address = reinterpret_cast<uintptr_t>(current);
    const auto total = message->msg_controllen;
    if (address < start || address % alignof(bionic_cmsghdr) || total < header) return nullptr;
    const auto offset = address - start;
    if (offset > total - header) return nullptr;
    const auto length = current->cmsg_len;
    if (length < header || length > SIZE_MAX - mask) return nullptr;
    const auto aligned = (length + mask) & ~mask;
    if (aligned > total - offset - header || aligned > UINTPTR_MAX - address) return nullptr;
    return reinterpret_cast<bionic_cmsghdr*>(address + aligned);
}

int bionic_bind(int fd, const bionic_sockaddr* address, bionic_socklen_t length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    sockaddr_storage native{};
    int size;
    if (!input_address(address, length, native, size)) return -1;
    return result(bind(socket->value, reinterpret_cast<const sockaddr*>(&native), size));
}

int bionic_connect(int fd, const bionic_sockaddr* address, bionic_socklen_t length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    sockaddr_storage native{};
    int size;
    if (!input_address_checked(address, length, native, size)) return -1;
    if (connect(socket->value, reinterpret_cast<const sockaddr*>(&native), size) == 0) return 0;
    const int error = WSAGetLastError();
    return fail(error == WSAEWOULDBLOCK ? 115 : socket_error(error));
}

int bionic_listen(int fd, int backlog) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    return socket ? result(listen(socket->value, backlog)) : -1;
}

int bionic_accept4(int fd, bionic_sockaddr* address, bionic_socklen_t* length, int flags) {
    if (flags & ~(BIONIC_SOCK_CLOEXEC | BIONIC_SOCK_NONBLOCK)) return fail(22);
    const auto listener = bionic::vfs::lookup_socket(fd);
    if (!listener) return -1;
    if (address && !length) return fail(14);
    sockaddr_storage native{};
    int size = sizeof(native);
    const SOCKET accepted = accept(listener->value, reinterpret_cast<sockaddr*>(&native), &size);
    if (accepted == INVALID_SOCKET) return fail(socket_error(WSAGetLastError()));
    const int result_fd = adopt_socket(accepted, flags);
    if (result_fd >= 0 && address) output_address(native, size, address, length);
    return result_fd;
}

int bionic_accept(int fd, bionic_sockaddr* address, bionic_socklen_t* length) {
    return bionic_accept4(fd, address, length, 0);
}

int bionic_getsockname(int fd, bionic_sockaddr* address, bionic_socklen_t* length) {
    return socket_name(fd, address, length, false);
}

int bionic_getpeername(int fd, bionic_sockaddr* address, bionic_socklen_t* length) {
    return socket_name(fd, address, length, true);
}

int bionic_shutdown(int fd, int how) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    return socket ? result(shutdown(socket->value, how)) : -1;
}

int64_t bionic_send(int fd, const void* buffer, size_t length, int flags) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    return socket ? bionic::vfs::socket_send(*socket, buffer, length, flags) : -1;
}

int64_t bionic_recv(int fd, void* buffer, size_t length, int flags) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    return socket ? bionic::vfs::socket_receive(*socket, buffer, length, flags) : -1;
}

int64_t bionic_sendto(int fd, const void* buffer, size_t length, int flags,
                       const bionic_sockaddr* address, bionic_socklen_t address_length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!address) return bionic::vfs::socket_send(*socket, buffer, length, flags);
    if (flags & ~guest_send_flags) return fail(95);
    if (!buffer && length) return fail(14);
    if (length > INT_MAX) return fail(90);
    sockaddr_storage native{};
    int size;
    if (!input_address_checked(address, address_length, native, size)) return -1;
    const char unused = 0;
    return result(sendto(socket->value, buffer ? static_cast<const char*>(buffer) : &unused,
                         static_cast<int>(length), flags & (MSG_OOB | MSG_DONTROUTE),
                         reinterpret_cast<const sockaddr*>(&native), size));
}

int64_t bionic_recvfrom(int fd, void* buffer, size_t length, int flags,
                         bionic_sockaddr* address, bionic_socklen_t* address_length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!address) return bionic::vfs::socket_receive(*socket, buffer, length, flags);
    if (!address_length || (!buffer && length)) return fail(14);
    if (flags & ~guest_receive_flags) return fail(95);
    const int capacity = static_cast<int>((std::min)(length, size_t{INT_MAX}));
    sockaddr_storage native{};
    int size = sizeof(native);
    char unused;
    const int received = receive_result(recvfrom(socket->value,
        buffer ? static_cast<char*>(buffer) : &unused, capacity, receive_flags(flags),
        reinterpret_cast<sockaddr*>(&native), &size), capacity);
    if (received >= 0) {
        if (native.ss_family == AF_INET || native.ss_family == AF_INET6) {
            output_address(native, size, address, address_length);
        } else {
            *address_length = 0;
        }
    }
    return received;
}

int64_t bionic_sendmsg(int fd, const bionic_msghdr* message, int flags) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!message) return fail(14);
    if ((flags & ~guest_send_flags) || message->msg_controllen) return fail(95);
    try {
        MessageBuffers buffers;
        if (!buffers.load(*message)) return -1;
        DWORD sent = 0;
        const DWORD native_flags = flags & (MSG_OOB | MSG_DONTROUTE);
        int status;
        if (message->msg_name) {
            sockaddr_storage address{};
            int length;
            if (!input_address_checked(static_cast<const bionic_sockaddr*>(message->msg_name),
                                       message->msg_namelen, address, length)) return -1;
            status = WSASendTo(socket->value, buffers.buffers.data(), buffers.count(), &sent,
                               native_flags, reinterpret_cast<const sockaddr*>(&address),
                               length, nullptr, nullptr);
        } else {
            status = WSASend(socket->value, buffers.buffers.data(), buffers.count(), &sent,
                             native_flags, nullptr, nullptr);
        }
        return status == SOCKET_ERROR ? fail(socket_error(WSAGetLastError())) : sent;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int64_t bionic_recvmsg(int fd, bionic_msghdr* message, int flags) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!message) return fail(14);
    const int supported_flags = guest_receive_flags |
        (socket->fixed_224_byte_records ? guest_msg_dontwait : 0);
    if (flags & ~supported_flags) return fail(95);
    try {
        MessageBuffers buffers;
        if (!buffers.load(*message)) return -1;
        if (socket->fixed_224_byte_records) {
            if (buffers.capacity < socket->receive_record.size()) return fail(90);
            std::array<std::byte, 224> record{};
            const auto received = bionic::vfs::socket_receive(
                *socket, record.data(), record.size(), flags);
            if (received < 0) return -1;
            size_t copied = 0;
            for (const auto& buffer : buffers.buffers) {
                const auto remaining = static_cast<size_t>(received) - copied;
                const auto count = (std::min)(remaining, static_cast<size_t>(buffer.len));
                if (!count) break;
                std::memcpy(buffer.buf, record.data() + copied, count);
                copied += count;
            }
            if (message->msg_name) message->msg_namelen = 0;
            message->msg_controllen = 0;
            message->msg_flags = 0;
            return received;
        }
        DWORD received = 0;
        DWORD native_flags = receive_flags(flags);
        sockaddr_storage address{};
        int length = sizeof(address);
        const int status = message->msg_name ?
            WSARecvFrom(socket->value, buffers.buffers.data(), buffers.count(), &received,
                        &native_flags, reinterpret_cast<sockaddr*>(&address), &length,
                        nullptr, nullptr) :
            WSARecv(socket->value, buffers.buffers.data(), buffers.count(), &received,
                    &native_flags, nullptr, nullptr);
        bool truncated = (native_flags & MSG_PARTIAL) != 0;
        if (status == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            if (error != WSAEMSGSIZE) return fail(socket_error(error));
            truncated = true;
            received = buffers.capacity;
        }
        if (message->msg_name && (address.ss_family == AF_INET || address.ss_family == AF_INET6)) {
            output_address(address, length, static_cast<bionic_sockaddr*>(message->msg_name),
                           &message->msg_namelen);
        } else {
            message->msg_namelen = 0;
        }
        message->msg_controllen = 0;
        message->msg_flags = truncated ? BIONIC_MSG_TRUNC : 0;
        if (native_flags & MSG_OOB) message->msg_flags |= MSG_OOB;
        return received;
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}

int bionic_getsockopt(int fd, int level, int option, void* value, bionic_socklen_t* length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    if (!length || (!value && *length)) return fail(14);
    int native_level, native_option;
    if (!socket_option(level, option, native_level, native_option)) return fail(92);
    int data = 0;
    int size = sizeof(data);
    const int status = getsockopt(socket->value, native_level, native_option,
                                   reinterpret_cast<char*>(&data), &size);
    if (status == SOCKET_ERROR) return fail(socket_error(WSAGetLastError()));
    if (native_level == SOL_SOCKET && native_option == SO_TYPE && socket->guest_type >= 0)
        data = socket->guest_type;
    if (native_level == SOL_SOCKET && native_option == SO_ERROR && data) data = socket_error(data);
    const auto copied = (std::min)(*length, static_cast<bionic_socklen_t>(sizeof(data)));
    if (copied) std::memcpy(value, &data, copied);
    *length = copied;
    return 0;
}

int bionic_setsockopt(int fd, int level, int option, const void* value, bionic_socklen_t length) {
    const auto socket = bionic::vfs::lookup_socket(fd);
    if (!socket) return -1;
    int native_level, native_option;
    if (!socket_option(level, option, native_level, native_option)) return fail(92);
    if (!value) return fail(14);
    if (length < sizeof(int)) return fail(22);
    int data;
    std::memcpy(&data, value, sizeof(data));
    return result(setsockopt(socket->value, native_level, native_option,
                             reinterpret_cast<const char*>(&data), sizeof(data)));
}
