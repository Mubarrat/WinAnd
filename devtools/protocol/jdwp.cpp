#include <winsock2.h>

#include "jdwp.h"
#include "encoding.h"

#include <array>
#include <stdexcept>

namespace winand::devtools {
namespace {

struct Winsock {
    Winsock() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            throw std::runtime_error("Could not initialize Winsock");
    }
    ~Winsock() { WSACleanup(); }
};

struct Connection {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ~Connection() { if (socket != INVALID_SOCKET) closesocket(socket); }
};

void Send(SOCKET socket, std::string_view bytes) {
    while (!bytes.empty()) {
        const int count = send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (count <= 0) throw std::runtime_error("JDWP send failed");
        bytes.remove_prefix(count);
    }
}

void Receive(SOCKET socket, char* bytes, int size) {
    while (size) {
        const int count = recv(socket, bytes, size, 0);
        if (count <= 0) throw std::runtime_error("JDWP receive failed or timed out");
        bytes += count;
        size -= count;
    }
}

uint32_t ReadInt(std::string_view& bytes) {
    if (bytes.size() < 4) throw std::runtime_error("Truncated JDWP integer");
    uint32_t value = 0;
    for (const unsigned char byte : bytes.substr(0, 4))
        value = (value << 8) | byte;
    bytes.remove_prefix(4);
    return value;
}

std::wstring ReadString(std::string_view& bytes) {
    const auto length = ReadInt(bytes);
    if (length > bytes.size()) throw std::runtime_error("Truncated JDWP string");
    auto value = utf16(bytes.substr(0, length));
    bytes.remove_prefix(length);
    return value;
}

} // namespace

Value::Object ReadJdwpVersion(unsigned short port) {
    const Winsock winsock;
    const Connection connection;
    const auto socket = connection.socket;
    if (socket == INVALID_SOCKET) throw std::runtime_error("Could not open JDWP socket");

    DWORD timeout = 1500;
    const auto* option = reinterpret_cast<const char*>(&timeout);
    if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, option, sizeof(timeout)) ||
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, option, sizeof(timeout)))
        throw std::runtime_error("Could not configure JDWP timeouts");

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)))
        throw std::runtime_error("Could not connect to the local JDWP endpoint");

    constexpr std::string_view handshake = "JDWP-Handshake";
    Send(socket, handshake);
    std::array<char, handshake.size()> echo{};
    Receive(socket, echo.data(), static_cast<int>(echo.size()));
    if (std::string_view(echo.data(), echo.size()) != handshake)
        throw std::runtime_error("Invalid JDWP handshake");

    constexpr char command[] = {0, 0, 0, 11, 0, 0, 0, 1, 0, 1, 1};
    Send(socket, {command, sizeof(command)});
    for (int packet = 0; packet < 16; ++packet) {
        std::array<char, 11> header{};
        Receive(socket, header.data(), static_cast<int>(header.size()));
        std::string_view fields(header.data(), header.size());
        const auto length = ReadInt(fields);
        const auto id = ReadInt(fields);
        if (length < header.size() || length > 1024 * 1024)
            throw std::runtime_error("Invalid JDWP packet length");
        std::string payload(length - header.size(), '\0');
        Receive(socket, payload.data(), static_cast<int>(payload.size()));
        if ((static_cast<unsigned char>(fields[0]) & 0x80) == 0) continue;
        if (id != 1 || fields[1] || fields[2])
            throw std::runtime_error("JDWP Version request failed");

        std::string_view data(payload);
        Value::Object version;
        version.emplace(L"description", Value{ReadString(data)});
        version.emplace(L"jdwpMajor", Value{static_cast<double>(ReadInt(data))});
        version.emplace(L"jdwpMinor", Value{static_cast<double>(ReadInt(data))});
        version.emplace(L"vmVersion", Value{ReadString(data)});
        version.emplace(L"vmName", Value{ReadString(data)});
        if (!data.empty()) throw std::runtime_error("Unexpected data in JDWP Version reply");
        return version;
    }
    throw std::runtime_error("JDWP endpoint did not reply to Version");
}

} // namespace winand::devtools
