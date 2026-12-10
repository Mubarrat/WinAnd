#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "libc/sys/socket.h"
#include "libc/unistd.h"
#include "libc/errno.h"
#include "winand/guest_syscall.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>

bool run_fixed_record_socket_test() {
    const auto fail = [](const char* stage) {
        std::fprintf(stderr, "Fixed-record socket test failed at %s\n", stage);
        return false;
    };
    struct WinsockSession {
        WinsockSession() : status(WSAStartup(MAKEWORD(2, 2), &data)) {}
        ~WinsockSession() { if (status == 0) WSACleanup(); }
        WSADATA data{};
        int status;
    } winsock;
    if (winsock.status != 0) return fail("WSAStartup");

    const HMODULE winsock_module = GetModuleHandleW(L"ws2_32.dll");
    using Bind = int (WSAAPI *)(SOCKET, const sockaddr*, int);
    using GetSocketName = int (WSAAPI *)(SOCKET, sockaddr*, int*);
    using Listen = int (WSAAPI *)(SOCKET, int);
    using Connect = int (WSAAPI *)(SOCKET, const sockaddr*, int);
    using Accept = SOCKET (WSAAPI *)(SOCKET, sockaddr*, int*);
    using Send = int (WSAAPI *)(SOCKET, const char*, int, int);
    const auto native_bind = reinterpret_cast<Bind>(GetProcAddress(winsock_module, "bind"));
    const auto native_getsockname = reinterpret_cast<GetSocketName>(
        GetProcAddress(winsock_module, "getsockname"));
    const auto native_listen = reinterpret_cast<Listen>(GetProcAddress(winsock_module, "listen"));
    const auto native_connect = reinterpret_cast<Connect>(GetProcAddress(winsock_module, "connect"));
    const auto native_accept = reinterpret_cast<Accept>(GetProcAddress(winsock_module, "accept"));
    const auto native_send = reinterpret_cast<Send>(GetProcAddress(winsock_module, "send"));
    if (!native_bind || !native_getsockname || !native_listen || !native_connect ||
        !native_accept || !native_send) return fail("Winsock entry point lookup");

    struct NativeSockets {
        SOCKET listener = INVALID_SOCKET;
        SOCKET client = INVALID_SOCKET;
        SOCKET receiver = INVALID_SOCKET;
        ~NativeSockets() {
            if (receiver != INVALID_SOCKET) closesocket(receiver);
            if (client != INVALID_SOCKET) closesocket(client);
            if (listener != INVALID_SOCKET) closesocket(listener);
        }
    } sockets;

    sockets.listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (sockets.listener == INVALID_SOCKET) return fail("listener creation");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (native_bind(sockets.listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) ==
        SOCKET_ERROR) return fail("bind");
    int address_size = sizeof(address);
    if (native_getsockname(sockets.listener, reinterpret_cast<sockaddr*>(&address), &address_size) ==
        SOCKET_ERROR || native_listen(sockets.listener, 1) == SOCKET_ERROR) return fail("listen");

    sockets.client = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (sockets.client == INVALID_SOCKET ||
        native_connect(sockets.client, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) ==
            SOCKET_ERROR) return fail("connect");
    sockets.receiver = native_accept(sockets.listener, nullptr, nullptr);
    if (sockets.receiver == INVALID_SOCKET) return fail("accept");

    WSAPROTOCOL_INFOW protocol_info{};
    if (WSADuplicateSocketW(sockets.receiver, GetCurrentProcessId(), &protocol_info) == SOCKET_ERROR)
        return fail("duplicate receiver");
    const int guest_fd = bionic_socket_import_protocol_info(&protocol_info,
        sizeof(protocol_info), 1u);
    if (guest_fd < 0) return fail("Bionic socket import");

    std::array<std::byte, 224> expected{};
    std::array<std::byte, 224> actual{};
    for (size_t index = 0; index < expected.size(); ++index)
        expected[index] = static_cast<std::byte>(index & 0xff);

    bool passed = bionic_recv(guest_fd, actual.data(), actual.size(), 0) == -1;
    passed = passed && native_send(sockets.client,
        reinterpret_cast<const char*>(expected.data()), 80, 0) == 80;
    passed = passed && bionic_recv(guest_fd, actual.data(), actual.size(), 0) == -1;
    passed = passed && native_send(sockets.client,
        reinterpret_cast<const char*>(expected.data() + 80), 144, 0) == 144;

    const ULONGLONG deadline = GetTickCount64() + 1000;
    int64_t received = -1;
    while (passed && received < 0 && GetTickCount64() < deadline) {
        received = bionic_recv(guest_fd, actual.data(), actual.size(), 0);
        if (received < 0) Sleep(1);
    }
    passed = passed && received == static_cast<int64_t>(actual.size()) && actual == expected;

    std::array<std::byte, 100> first{};
    std::array<std::byte, 124> second{};
    iovec vectors[]{{first.data(), first.size()}, {second.data(), second.size()}};
    bionic_msghdr message{nullptr, 0, vectors, 2, nullptr, 0, 0};
    if (!passed || native_send(sockets.client,
            reinterpret_cast<const char*>(expected.data()), 80, 0) != 80)
        return fail("MSG_DONTWAIT test setup");
    const auto partial_message = winand_guest_raw_syscall(47, guest_fd,
        reinterpret_cast<uintptr_t>(&message), BIONIC_MSG_DONTWAIT, 0, 0, 0);
    if (partial_message != -11)
        return fail("MSG_DONTWAIT partial record handling");
    if (native_send(sockets.client,
            reinterpret_cast<const char*>(expected.data() + 80), 144, 0) != 144)
        return fail("MSG_DONTWAIT test completion send");
    const ULONGLONG message_deadline = GetTickCount64() + 1000;
    int64_t message_received = -1;
    while (passed && message_received < 0 && GetTickCount64() < message_deadline) {
        message_received = winand_guest_raw_syscall(47, guest_fd,
            reinterpret_cast<uintptr_t>(&message), BIONIC_MSG_DONTWAIT, 0, 0, 0);
        if (message_received < 0) Sleep(1);
    }
    if (message_received != static_cast<int64_t>(expected.size()))
        return fail("recvmsg fixed record completion");
    passed = std::equal(first.begin(), first.end(), expected.begin()) &&
        std::equal(second.begin(), second.end(), expected.begin() + first.size());
    const int close_status = close(guest_fd);
    if (!passed) return fail("fragmented recv/recvmsg record receive");
    if (close_status != 0) return fail("Bionic close");
    return true;
}
