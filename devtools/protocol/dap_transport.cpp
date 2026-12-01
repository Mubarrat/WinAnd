#include "dap_transport.h"
#include "json.h"

#include <algorithm>
#include <cstdio>
#include <iostream>

namespace winand::devtools {

TcpTransport::~TcpTransport() {
    if (peer != INVALID_SOCKET) closesocket(peer);
    if (listener != INVALID_SOCKET) closesocket(listener);
    if (started) WSACleanup();
}

bool TcpTransport::Accept(unsigned short port) {
    WSADATA data{};
    started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    if (!started) return false;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) return false;
    const BOOL exclusive = TRUE;
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive), sizeof(exclusive))) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    int size = sizeof(address);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), size) ||
        listen(listener, 1) || getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size)) return false;
    std::fprintf(stderr, "DAP listening on 127.0.0.1:%u\n", static_cast<unsigned>(ntohs(address.sin_port)));
    std::fflush(stderr);
    peer = accept(listener, nullptr, nullptr);
    closesocket(listener);
    listener = INVALID_SOCKET;
    const DWORD timeout = 2000;
    return peer != INVALID_SOCKET && !setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO,
        reinterpret_cast<const char*>(&timeout), sizeof(timeout));
}


InputState DapInput::Next(std::string& payload) {
    if (const auto state = framing_.Next(payload); state != InputState::Waiting) return state;

    char buffer[4096];
    if (socket_ != INVALID_SOCKET) {
        fd_set readers{};
        FD_SET(socket_, &readers);
        timeval timeout{};
        const int ready = select(0, &readers, nullptr, nullptr, &timeout);
        if (ready == 0) return InputState::Waiting;
        if (ready < 0) return InputState::Invalid;
        const int count = recv(socket_, buffer, sizeof(buffer), 0);
        if (count <= 0) return count == 0 && framing_.Empty() ? InputState::End : InputState::Invalid;
        if (!framing_.Append(std::string_view(buffer, static_cast<std::size_t>(count)))) return InputState::Invalid;
        return framing_.Next(payload);
    }
    DWORD available = sizeof(buffer);
    if (pipe_) {
        if (!::PeekNamedPipe(handle_, nullptr, 0, nullptr, &available, nullptr))
            return framing_.Empty() ? InputState::End : InputState::Invalid;
        if (!available) return InputState::Waiting;
    }

    DWORD count = 0;
    if (!::ReadFile(handle_, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) || !count)
        return framing_.Empty() ? InputState::End : InputState::Invalid;
    if (!framing_.Append(std::string_view(buffer, count))) return InputState::Invalid;
    return framing_.Next(payload);
}

bool WriteFrame(SOCKET socket, Value::Object response) {
    const auto json = winand::JsonSerializer::Serialize(Value{std::move(response)}, 0);
    const auto utf8 = winand::encode_text(json, winand::Encoding::Utf8);
    if (utf8.empty() || utf8.size() > DapFraming::max_output) return false;
    const auto frame = DapFraming::Encode(utf8);
    if (socket == INVALID_SOCKET) {
        std::cout.write(frame.data(), static_cast<std::streamsize>(frame.size()));
        return static_cast<bool>(std::cout.flush());
    }
    std::string_view remaining(frame);
    while (!remaining.empty()) {
        const auto chunk = (std::min)(remaining.size(), std::size_t{65536});
        const int sent = send(socket, remaining.data(), static_cast<int>(chunk), 0);
        if (sent <= 0) return false;
        remaining.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
}


} // namespace winand::devtools
