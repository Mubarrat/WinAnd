#include <winsock2.h>

#include "jdwp.h"
#include "encoding.h"

#include <array>
#include <charconv>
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

struct SocketHandle {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ~SocketHandle() { if (socket != INVALID_SOCKET) closesocket(socket); }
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

uint64_t ReadId(std::string_view& bytes, unsigned size) {
    if (!size || size > 8 || bytes.size() < size) throw std::runtime_error("Invalid JDWP ID size");
    uint64_t value = 0;
    for (const unsigned char byte : bytes.substr(0, size)) value = (value << 8) | byte;
    bytes.remove_prefix(size);
    return value;
}

std::wstring HexId(uint64_t value) {
    wchar_t buffer[20]{};
    swprintf_s(buffer, L"0x%llx", static_cast<unsigned long long>(value));
    return buffer;
}

void AppendId(std::string& bytes, uint64_t value, unsigned size) {
    if (!size || size > 8 || (size < 8 && (value >> (size * 8))))
        throw std::runtime_error("Invalid JDWP ID");
    while (size) bytes.push_back(static_cast<char>(value >> (--size * 8)));
}

} // namespace

struct JdwpSession::Connection {
    explicit Connection(unsigned short port);
    std::string Request(unsigned char command, unsigned char set = 1, std::string_view arguments = {});
    Winsock winsock;
    SocketHandle handle;
    uint32_t next_id = 0;
};

JdwpSession::Connection::Connection(unsigned short port) {
    const auto socket = handle.socket;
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

}

std::string JdwpSession::Connection::Request(unsigned char operation, unsigned char set, std::string_view arguments) {
    const auto socket = handle.socket;
    const auto request_id = ++next_id;
    std::string packet;
    AppendId(packet, 11 + arguments.size(), 4);
    AppendId(packet, request_id, 4);
    packet.push_back(0);
    packet.push_back(static_cast<char>(set));
    packet.push_back(static_cast<char>(operation));
    packet += arguments;
    Send(socket, packet);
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
        if (id != request_id || fields[1] || fields[2])
            throw std::runtime_error("JDWP VM command failed");
        return payload;
    }
    throw std::runtime_error("JDWP endpoint did not reply");
}

JdwpSession::JdwpSession(unsigned short port) : connection_(std::make_unique<Connection>(port)) {}
JdwpSession::~JdwpSession() = default;

Value::Object JdwpSession::Version() {
    const auto payload = connection_->Request(1);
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

Value::Array JdwpSession::Threads() {
    const auto sizes = connection_->Request(7);
    std::string_view sizes_view(sizes);
    ReadInt(sizes_view);
    ReadInt(sizes_view);
    const auto object_size = ReadInt(sizes_view);
    const auto reply = connection_->Request(4);
    std::string_view data(reply);
    const auto count = ReadInt(data);
    if (count > 4096) throw std::runtime_error("Too many JDWP threads");
    Value::Array threads;
    for (uint32_t index = 0; index < count; ++index)
        threads.emplace_back(Value::Object{{L"id", Value{HexId(ReadId(data, object_size))}}});
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP thread data");
    return threads;
}

Value::Array JdwpSession::Stack(std::wstring_view thread) {
    const auto id = encode_text(thread, Encoding::Utf8);
    if (!id.starts_with("0x")) throw std::runtime_error("Use a hexadecimal Java thread ID");
    uint64_t thread_id = 0;
    const auto parsed = std::from_chars(id.data() + 2, id.data() + id.size(), thread_id, 16);
    if (!thread_id || parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size())
        throw std::runtime_error("Invalid Java thread ID");
    const auto sizes = connection_->Request(7);
    std::string_view sizes_view(sizes);
    ReadInt(sizes_view);
    const auto method_size = ReadInt(sizes_view);
    const auto object_size = ReadInt(sizes_view);
    const auto type_size = ReadInt(sizes_view);
    const auto frame_size = ReadInt(sizes_view);
    std::string arguments;
    AppendId(arguments, thread_id, object_size);
    AppendId(arguments, 0, 4);
    AppendId(arguments, 0xffffffff, 4);
    const auto reply = connection_->Request(6, 11, arguments);
    std::string_view data(reply);
    const auto count = ReadInt(data);
    if (count > 4096) throw std::runtime_error("Too many JDWP frames");
    Value::Array frames;
    for (uint32_t index = 0; index < count; ++index) {
        const auto frame = ReadId(data, frame_size);
        const auto tag = ReadId(data, 1);
        const auto type = ReadId(data, type_size);
        const auto method = ReadId(data, method_size);
        const auto location = ReadId(data, 8);
        frames.emplace_back(Value::Object{{L"id", Value{HexId(frame)}}, {L"typeTag", Value{static_cast<double>(tag)}},
            {L"typeId", Value{HexId(type)}}, {L"methodId", Value{HexId(method)}}, {L"codeIndex", Value{HexId(location)}}});
    }
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP stack data");
    return frames;
}

void JdwpSession::Suspend() { connection_->Request(8); }
void JdwpSession::Resume() { connection_->Request(9); }

Value::Object ReadJdwpVersion(unsigned short port) {
    return JdwpSession(port).Version();
}

} // namespace winand::devtools
