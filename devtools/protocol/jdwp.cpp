#include <winsock2.h>

#include "jdwp.h"
#include "jdwp_run_state.h"
#include "encoding.h"

#include <array>
#include <charconv>
#include <stdexcept>
#include <deque>
#include <chrono>
#include <algorithm>
#include <filesystem>
#include <bit>
#include <limits>
#include <set>
#ifdef _WIN32
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#endif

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
        WaitForJdwpRunnable();
        const int count = send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (count <= 0) throw JdwpTransportError("JDWP send failed");
        bytes.remove_prefix(count);
    }
}

void Receive(SOCKET socket, char* bytes, int size) {
    JdwpDeadline deadline(std::chrono::seconds(10));
    while (size) {
        deadline.Check();
        fd_set readers{};
        FD_SET(socket, &readers);
        timeval timeout{0, 100000};
        const int ready = select(0, &readers, nullptr, nullptr, &timeout);
        if (ready < 0) throw JdwpTransportError("JDWP handshake select failed");
        if (!ready) continue;
        const int count = recv(socket, bytes, size, 0);
        if (count <= 0) throw JdwpTransportError("JDWP handshake failed or connection closed");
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
    explicit Connection(SocketHandle& accepted);
    void Handshake();
    struct Field { uint64_t id, declaring_type; std::wstring name, signature; };
    std::vector<Field> InstanceFields(uint64_t object);
    Value::Object ReadValue(std::wstring name, std::wstring signature, std::string_view& data, unsigned tag);
    std::string Request(unsigned char command, unsigned char set = 1, std::string_view arguments = {},
                        std::chrono::milliseconds timeout = std::chrono::seconds(5));
    Winsock winsock;
    SocketHandle handle;
    uint32_t next_id = 0;
    bool transport_failed = false;
    unsigned field_size = 0, method_size = 0, object_size = 0, type_size = 0, frame_size = 0;
    std::string buffered;
    std::deque<std::string> events;
    struct Packet { uint32_t id; unsigned flags, a, b; std::string payload; };
    std::optional<Packet> ReadPacket(JdwpDeadline* deadline);
    void Queue(Packet packet);
    JdwpLocation Location(std::string_view& data) const;
    void AppendLocation(std::string& data, const JdwpLocation& location) const;
};

JdwpSession::Connection::Connection(unsigned short port) {
    const auto socket = handle.socket;
    if (socket == INVALID_SOCKET) throw std::runtime_error("Could not open JDWP socket");

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)))
        throw std::runtime_error("Could not connect to the local JDWP endpoint");
    Handshake();
}

JdwpSession::Connection::Connection(SocketHandle& accepted) {
    if (handle.socket != INVALID_SOCKET) closesocket(handle.socket);
    handle.socket = accepted.socket; accepted.socket = INVALID_SOCKET;
    Handshake();
}

void JdwpSession::Connection::Handshake() {
    const auto socket = handle.socket;
    DWORD timeout = 1500;
    const auto* option = reinterpret_cast<const char*>(&timeout);
    if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, option, sizeof(timeout)) ||
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, option, sizeof(timeout)))
        throw std::runtime_error("Could not configure JDWP timeouts");

    constexpr std::string_view handshake = "JDWP-Handshake";
    Send(socket, handshake);
    std::array<char, handshake.size()> echo{};
    Receive(socket, echo.data(), static_cast<int>(echo.size()));
    if (std::string_view(echo.data(), echo.size()) != handshake)
        throw std::runtime_error("Invalid JDWP handshake");

}

std::optional<JdwpSession::Connection::Packet> JdwpSession::Connection::ReadPacket(JdwpDeadline* deadline) {
    const bool blocking = deadline != nullptr;
    for (;;) {
        if (deadline) deadline->Check();
        else CheckJdwpCancelled();
        if (buffered.size() >= 11) {
            std::string_view fields(buffered);
            const auto length = ReadInt(fields);
            const auto id = ReadInt(fields);
            if (length < 11 || length > 32 * 1024 * 1024) throw JdwpTransportError("Invalid JDWP packet length");
            if (buffered.size() >= length) {
                Packet packet{id, static_cast<unsigned char>(fields[0]), static_cast<unsigned char>(fields[1]),
                    static_cast<unsigned char>(fields[2]), buffered.substr(11, length - 11)};
                buffered.erase(0, length);
                return packet;
            }
        }
        fd_set readers{};
        FD_SET(handle.socket, &readers);
        timeval timeout{0, blocking ? 100000 : 0};
        const int ready = select(0, &readers, nullptr, nullptr, &timeout);
        if (ready < 0) throw JdwpTransportError("JDWP select failed");
        if (!ready) {
            if (!blocking) return std::nullopt;
            continue;
        }
        char bytes[16384];
        const int count = recv(handle.socket, bytes, sizeof(bytes), 0);
        if (count <= 0) throw JdwpTransportError("JDWP connection closed");
        buffered.append(bytes, count);
    }
}

void JdwpSession::Connection::Queue(Packet packet) {
    // ART can interleave unsolicited Android DDMS chunks with JDWP replies
    // and composite events. They carry telemetry, not suspension events.
    if (packet.flags == 0 && packet.a == 199 && packet.b == 1) return;
    if (packet.flags != 0 || packet.a != 64 || packet.b != 100)
        throw JdwpTransportError("Unexpected JDWP VM packet (id " + std::to_string(packet.id) +
            ", flags " + std::to_string(packet.flags) + ", fields " +
            std::to_string(packet.a) + ":" + std::to_string(packet.b) + ")");
    if (events.size() >= 4096) throw JdwpTransportError("JDWP event queue overflow");
    events.push_back(std::move(packet.payload));
}

std::string JdwpSession::Connection::Request(unsigned char operation, unsigned char set, std::string_view arguments,
                                            std::chrono::milliseconds timeout) {
    if (transport_failed) throw JdwpTransportError("JDWP transport is no longer synchronized");
    WaitForJdwpRunnable();
    const auto request_id = ++next_id;
    std::string packet;
    AppendId(packet, 11 + arguments.size(), 4);
    AppendId(packet, request_id, 4);
    packet.push_back(0);
    packet.push_back(static_cast<char>(set));
    packet.push_back(static_cast<char>(operation));
    packet += arguments;
    try {
        Send(handle.socket, packet);
        JdwpDeadline deadline(timeout);
        for (;;) {
            auto reply = ReadPacket(&deadline);
            if (reply->flags == 0) { Queue(std::move(*reply)); continue; }
            if (reply->flags != 0x80 || reply->id != request_id) throw JdwpTransportError("Unexpected JDWP reply ID");
            const auto error = (reply->a << 8) | reply->b;
            if (error) throw std::runtime_error("JDWP error " + std::to_string(error) + " (" + std::to_string(set) + ":" + std::to_string(operation) + ")");
            return std::move(reply->payload);
        }
    } catch (const JdwpTransportError& error) {
        transport_failed = true;
        throw JdwpTransportError(std::string(error.what()) + " (command " +
            std::to_string(set) + ":" + std::to_string(operation) + ")");
    }
}

JdwpLocation JdwpSession::Connection::Location(std::string_view& data) const {
    JdwpLocation result;
    result.tag = static_cast<unsigned>(ReadId(data, 1));
    result.type = ReadId(data, type_size);
    result.method = ReadId(data, method_size);
    result.index = ReadId(data, 8);
    return result;
}
void JdwpSession::Connection::AppendLocation(std::string& data, const JdwpLocation& location) const {
    AppendId(data, location.tag, 1);
    AppendId(data, location.type, type_size);
    AppendId(data, location.method, method_size);
    AppendId(data, location.index, 8);
}

JdwpSession::JdwpSession(unsigned short port) : connection_(std::make_unique<Connection>(port)) { Initialize(); }
JdwpSession::JdwpSession(std::unique_ptr<Connection> connection) : connection_(std::move(connection)) { Initialize(); }
void JdwpSession::Initialize() {
    auto& c = *connection_;
    const auto reply = c.Request(7);
    std::string_view data(reply);
    for (auto* size : {&c.field_size, &c.method_size, &c.object_size, &c.type_size, &c.frame_size}) {
        *size = ReadInt(data);
        if (!*size || *size > 8) throw std::runtime_error("Invalid JDWP ID sizes");
    }
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP ID sizes data");
}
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
    const auto object_size = connection_->object_size;
    const auto reply = connection_->Request(4);
    std::string_view data(reply);
    const auto count = ReadInt(data);
    if (count > 4096) throw std::runtime_error("Too many JDWP threads");
    Value::Array threads;
    for (uint32_t index = 0; index < count; ++index) {
        const auto id = ReadId(data, object_size);
        std::string args;
        AppendId(args, id, object_size);
        std::wstring name = HexId(id);
        try { const auto result = connection_->Request(1, 11, args); std::string_view view(result); name = ReadString(view); } catch (const std::exception&) {}
        threads.emplace_back(Value::Object{{L"id", Value{HexId(id)}}, {L"name", Value{name}}});
    }
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP thread data");
    return threads;
}

Value::Array JdwpSession::Stack(std::wstring_view thread) {
    const auto thread_id = ParseId(thread);
    const auto& c = *connection_;
    const auto method_size = c.method_size, object_size = c.object_size, type_size = c.type_size, frame_size = c.frame_size;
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
        Value::Object result{{L"id", Value{HexId(frame)}}, {L"typeTag", Value{static_cast<double>(tag)}},
            {L"typeId", Value{HexId(type)}}, {L"methodId", Value{HexId(method)}}, {L"codeIndex", Value{HexId(location)}},
            {L"name", Value{HexId(method)}}, {L"threadId", Value{HexId(thread_id)}}, {L"line", Value{0.0}}};
        std::string type_args;
        AppendId(type_args, type, type_size);
        std::wstring signature, source, method_name;
        try { auto r = connection_->Request(1, 2, type_args); std::string_view v(r); signature = ReadString(v); } catch (const std::exception&) {}
        try { auto r = connection_->Request(7, 2, type_args); std::string_view v(r); source = ReadString(v); } catch (const std::exception&) {}
        try {
            auto r = connection_->Request(5, 2, type_args); std::string_view v(r);
            const auto n = ReadInt(v);
            for (uint32_t i = 0; i < n; ++i) {
                const auto mid = ReadId(v, method_size);
                auto name = ReadString(v); ReadString(v); ReadInt(v);
                if (mid == method) method_name = std::move(name);
            }
        } catch (const std::exception&) {}
        if (!method_name.empty()) result[L"name"] = Value{signature + L"." + method_name};
        if (!source.empty()) {
            auto slash = signature.find_last_of(L'/');
            auto path = slash == signature.npos ? source : signature.substr(1, slash) + source;
            result[L"source"] = Value{Value::Object{{L"name", Value{source}}, {L"path", Value{path}}}};
        }
        try {
            auto args = type_args; AppendId(args, method, method_size);
            auto r = connection_->Request(1, 6, args); std::string_view v(r);
            ReadId(v, 8); ReadId(v, 8); const auto n = ReadInt(v);
            unsigned line = 0;
            for (uint32_t i = 0; i < n; ++i) {
                const auto code = ReadId(v, 8); const auto ln = ReadInt(v);
                if (location != UINT64_MAX && code <= location) line = ln;
            }
            result[L"line"] = Value{static_cast<double>(line)};
        } catch (const std::exception&) {}
        frames.emplace_back(std::move(result));
    }
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP stack data");
    return frames;
}

Value::Array JdwpSession::Locals(uint64_t thread, uint64_t frame, uint64_t type, uint64_t method, uint64_t index) {
    auto& c = *connection_;
    if (index == UINT64_MAX) return {};
    std::string args; AppendId(args, type, c.type_size); AppendId(args, method, c.method_size);
    const auto reply = c.Request(2, 6, args); std::string_view data(reply);
    ReadInt(data); const auto count = ReadInt(data);
    struct Slot { std::wstring name, signature; uint32_t slot; };
    std::vector<Slot> slots;
    for (uint32_t i = 0; i < count; ++i) {
        const auto start = ReadId(data, 8); auto name = ReadString(data); auto signature = ReadString(data);
        const auto length = ReadInt(data); const auto slot = ReadInt(data);
        if (index >= start && index - start < length && !signature.empty()) slots.push_back({std::move(name), std::move(signature), slot});
    }
    if (slots.empty()) return {};
    args.clear(); AppendId(args, thread, c.object_size); AppendId(args, frame, c.frame_size); AppendId(args, slots.size(), 4);
    for (const auto& slot : slots) { AppendId(args, slot.slot, 4); AppendId(args, slot.signature.front(), 1); }
    const auto values = c.Request(1, 16, args); std::string_view view(values);
    if (ReadInt(view) != slots.size()) throw std::runtime_error("Invalid JDWP local count");
    Value::Array result;
    for (const auto& slot : slots) {
        const auto tag = ReadId(view, 1);
        result.emplace_back(c.ReadValue(slot.name, slot.signature, view, static_cast<unsigned>(tag)));
    }
    if (!view.empty()) throw std::runtime_error("Unexpected JDWP local value data");
    return result;
}

Value::Object JdwpSession::Connection::ReadValue(std::wstring name, std::wstring signature, std::string_view& view, unsigned tag) {
        std::wstring text;
        uint64_t object_id = 0;
        switch (tag) {
        case 'Z': text = ReadId(view, 1) ? L"true" : L"false"; break;
        case 'B': text = std::to_wstring(static_cast<int>(static_cast<int8_t>(ReadId(view, 1)))); break;
        case 'C': text = std::to_wstring(ReadId(view, 2)); break;
        case 'S': text = std::to_wstring(static_cast<int16_t>(ReadId(view, 2))); break;
        case 'I': text = std::to_wstring(static_cast<int32_t>(ReadId(view, 4))); break;
        case 'J': text = std::to_wstring(static_cast<int64_t>(ReadId(view, 8))); break;
        case 'F': text = std::to_wstring(std::bit_cast<float>(static_cast<uint32_t>(ReadId(view, 4)))); break;
        case 'D': text = std::to_wstring(std::bit_cast<double>(ReadId(view, 8))); break;
        case 'V': text = L"void"; break;
        case '[': case 'L': case 's': case 't': case 'g': case 'l': case 'c': {
            const auto object = ReadId(view, object_size);
            object_id = object;
            text = object ? HexId(object) : L"null";
            if (object && tag == 's') {
                std::string string_args; AppendId(string_args, object, object_size);
                try { auto string_reply = Request(1, 10, string_args); std::string_view value(string_reply); text = L"\"" + ReadString(value) + L"\""; } catch (const std::exception&) {}
            }
            break;
        }
        default: throw std::runtime_error("Unknown JDWP value tag");
        }
    Value::Object result{{L"name", Value{std::move(name)}}, {L"value", Value{std::move(text)}}, {L"type", Value{std::move(signature)}}, {L"variablesReference", Value{0.0}}};
    if (object_id && tag != 's') { result[L"objectId"] = Value{HexId(object_id)}; result[L"objectTag"] = Value{double(tag)}; }
    return result;
}

uint32_t JdwpSession::Exceptions(bool caught, bool uncaught) {
    std::string args; AppendId(args, 4, 1); AppendId(args, 2, 1); AppendId(args, 1, 4);
    AppendId(args, 8, 1); AppendId(args, 0, connection_->type_size); AppendId(args, caught, 1); AppendId(args, uncaught, 1);
    auto reply = connection_->Request(1, 15, args); std::string_view data(reply); return ReadInt(data);
}

std::wstring JdwpSession::ObjectSignature(uint64_t object) {
    auto& c = *connection_; std::string args; AppendId(args, object, c.object_size);
    auto reply = c.Request(1, 9, args); std::string_view data(reply); ReadId(data, 1); auto type = ReadId(data, c.type_size);
    args.clear(); AppendId(args, type, c.type_size); reply = c.Request(1, 2, args); data = reply; return ReadString(data);
}

std::vector<JdwpSession::Connection::Field> JdwpSession::Connection::InstanceFields(uint64_t object) {
    std::string args; AppendId(args, object, object_size);
    auto reply = Request(1, 9, args); std::string_view data(reply); const auto kind = ReadId(data, 1); auto type = ReadId(data, type_size);
    std::vector<Field> fields;
    std::set<uint64_t> seen;
    while (type && seen.size() < 128 && seen.insert(type).second) {
        std::string a; AppendId(a, type, type_size); auto r = Request(4, 2, a); std::string_view v(r); const auto n = ReadInt(v);
        if (n > 65536) throw std::runtime_error("Too many fields");
        for (unsigned i = 0; i < n; ++i) {
            auto id = ReadId(v, field_size); auto name = ReadString(v); auto signature = ReadString(v); auto flags = ReadInt(v);
            if (!(flags & 8)) fields.push_back({id, type, std::move(name), std::move(signature)});
        }
        if (kind != 1) break;
        r = Request(1, 3, a); v = r; type = ReadId(v, type_size);
    }
    return fields;
}
unsigned JdwpSession::ChildCount(uint64_t object, unsigned tag) {
    auto& c = *connection_;
    if (!object) return 0;
    if (tag == '[') { std::string args; AppendId(args, object, c.object_size); auto reply = c.Request(1, 13, args); std::string_view data(reply); return ReadInt(data); }
    return static_cast<unsigned>(c.InstanceFields(object).size());
}

Value::Array JdwpSession::ExpandObject(uint64_t object, unsigned tag, unsigned start, unsigned count) {
    auto& c = *connection_; Value::Array result;
    if (!object || !count || count > 1000) return result;
    std::string args; AppendId(args, object, c.object_size);
    if (tag == '[') {
        auto reply = c.Request(1, 13, args); std::string_view data(reply); auto length = ReadInt(data);
        if (start >= length) return result;
        count = (std::min)(count, length - start); AppendId(args, start, 4); AppendId(args, count, 4);
        reply = c.Request(2, 13, args); data = reply;
        const auto element = static_cast<unsigned>(ReadId(data, 1)); auto n = ReadInt(data);
        if (n != count) throw std::runtime_error("Unexpected array length");
        for (unsigned i = 0; i < n; ++i) {
            const unsigned actual = element == '[' || element == 'L' || element == 's' || element == 't' || element == 'g' || element == 'l' || element == 'c' ? static_cast<unsigned>(ReadId(data, 1)) : element;
            result.emplace_back(c.ReadValue(L"[" + std::to_wstring(start+i) + L"]", std::wstring(1, static_cast<wchar_t>(actual)), data, actual));
        }
        if (!data.empty()) throw std::runtime_error("Unexpected array data");
        return result;
    }
    auto fields = c.InstanceFields(object);
    std::string reply; std::string_view data;
    if (start >= fields.size()) return result;
    count = (std::min)(count, static_cast<unsigned>(fields.size()-start)); AppendId(args, count, 4);
    for (unsigned i = 0; i < count; ++i) AppendId(args, fields[start+i].id, c.field_size);
    reply = c.Request(2, 9, args); data = reply;
    if (ReadInt(data) != count) throw std::runtime_error("Unexpected field count");
    for (unsigned i = 0; i < count; ++i) { auto& f = fields[start+i]; auto t = static_cast<unsigned>(ReadId(data, 1)); result.emplace_back(c.ReadValue(f.name, f.signature, data, t)); }
    if (!data.empty()) throw std::runtime_error("Unexpected field data");
    return result;
}

void JdwpSession::Suspend() { connection_->Request(8); }
void JdwpSession::Resume() { connection_->Request(9); }

uint64_t JdwpSession::ParseId(std::wstring_view thread) {
    const auto id = encode_text(thread, Encoding::Utf8);
    if (!id.starts_with("0x")) throw std::runtime_error("Use a hexadecimal JDWP ID");
    uint64_t value = 0;
    const auto parsed = std::from_chars(id.data() + 2, id.data() + id.size(), value, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size()) throw std::runtime_error("Invalid JDWP ID");
    return value;
}
std::wstring JdwpSession::FormatId(uint64_t id) { return HexId(id); }
std::string JdwpSession::Command(unsigned set, unsigned command, std::string_view payload) {
    if (!set || set > 255 || !command || command > 255) throw std::runtime_error("Invalid JDWP command");
    return connection_->Request(static_cast<unsigned char>(command), static_cast<unsigned char>(set), payload);
}
Value::Object JdwpSession::IdSizes() const {
    const auto& c = *connection_;
    return {{L"field", Value{double(c.field_size)}}, {L"method", Value{double(c.method_size)}}, {L"object", Value{double(c.object_size)}}, {L"referenceType", Value{double(c.type_size)}}, {L"frame", Value{double(c.frame_size)}}};
}
void JdwpSession::ResumeThread(uint64_t thread) { std::string args; AppendId(args, thread, connection_->object_size); connection_->Request(3, 11, args); }
void JdwpSession::Dispose() { connection_->Request(6); }
uint32_t JdwpSession::Step(uint64_t thread, unsigned depth, bool instruction) {
    if (depth > 2) throw std::runtime_error("Invalid JDWP step depth");
    std::string args;
    AppendId(args, 1, 1); AppendId(args, 2, 1); AppendId(args, 1, 4);
    AppendId(args, 10, 1); AppendId(args, thread, connection_->object_size);
    AppendId(args, instruction ? 0 : 1, 4); AppendId(args, depth, 4);
    const auto reply = connection_->Request(1, 15, args); std::string_view data(reply);
    return ReadInt(data);
}
uint32_t JdwpSession::Breakpoint(const JdwpLocation& location) {
    std::string args;
    AppendId(args, 2, 1); AppendId(args, 2, 1); AppendId(args, 1, 4); AppendId(args, 7, 1);
    connection_->AppendLocation(args, location);
    const auto reply = connection_->Request(1, 15, args); std::string_view data(reply); return ReadInt(data);
}
uint32_t JdwpSession::ClassPrepare(std::wstring_view pattern) {
    const auto text = encode_text(pattern, Encoding::Utf8);
    std::string args;
    AppendId(args, 8, 1); AppendId(args, 2, 1); AppendId(args, 1, 4); AppendId(args, 5, 1);
    AppendId(args, text.size(), 4); args += text;
    const auto reply = connection_->Request(1, 15, args); std::string_view data(reply); return ReadInt(data);
}
void JdwpSession::Clear(unsigned kind, uint32_t request) {
    std::string args; AppendId(args, kind, 1); AppendId(args, request, 4); connection_->Request(2, 15, args);
}
std::vector<std::wstring> JdwpSession::LoadedNestedClasses(std::wstring_view signature) {
    if (signature.empty() || signature.back() != L';') return {};
    const std::wstring prefix = std::wstring(signature.substr(0, signature.size() - 1)) + L"$";
    const auto reply = connection_->Request(3); std::string_view data(reply);
    const auto count = ReadInt(data);
    std::vector<std::wstring> result;
    for (uint32_t i = 0; i < count; ++i) {
        ReadId(data, 1); ReadId(data, connection_->type_size);
        auto name = ReadString(data); const auto status = ReadInt(data);
        if ((status & 2) && name.starts_with(prefix) && name.ends_with(L";")) result.push_back(std::move(name));
    }
    return result;
}

std::vector<JdwpLocation> JdwpSession::ResolveMethod(std::wstring_view signature, std::wstring_view name, std::wstring_view descriptor) {
    auto& c = *connection_;
    const auto text = encode_text(signature, Encoding::Utf8);
    std::string args; AppendId(args, text.size(), 4); args += text;
    const auto reply = c.Request(2, 1, args); std::string_view classes(reply);
    const auto count = ReadInt(classes);
    if (count > 4096) throw std::runtime_error("Too many matching Java classes");
    std::vector<JdwpLocation> result;
    for (uint32_t i = 0; i < count; ++i) {
        const auto tag = static_cast<unsigned>(ReadId(classes, 1));
        const auto type = ReadId(classes, c.type_size); const auto status = ReadInt(classes);
        if (!(status & 2)) continue;
        std::string type_args; AppendId(type_args, type, c.type_size);
        const auto methods_reply = c.Request(5, 2, type_args); std::string_view methods(methods_reply);
        const auto n = ReadInt(methods);
        if (n > 65536) throw std::runtime_error("Too many Java methods");
        for (uint32_t j = 0; j < n; ++j) {
            const auto method = ReadId(methods, c.method_size); const auto method_name = ReadString(methods);
            const auto method_descriptor = ReadString(methods); const auto flags = ReadInt(methods);
            if (method_name != name || (!descriptor.empty() && descriptor != method_descriptor) || (flags & 0x500)) continue;
            auto method_args = type_args; AppendId(method_args, method, c.method_size);
            const auto table_reply = c.Request(1, 6, method_args); std::string_view table(table_reply);
            const auto start = ReadId(table, 8); const auto end = ReadId(table, 8);
            if (start != UINT64_MAX && end != UINT64_MAX && start <= end) result.push_back({tag,type,method,start});
        }
    }
    return result;
}

std::optional<JdwpFieldWatch> JdwpSession::FindFieldWatch(uint64_t object, std::wstring_view name) {
    if (!object || name.empty()) return {};
    auto& c = *connection_;
    const auto capabilities = c.Request(17);
    if (capabilities.size() != 32) throw std::runtime_error("Invalid JDWP capabilities reply");
    // CapabilitiesNew: modification/access, followed by instance filters at index 11.
    if (!capabilities[11] || (!capabilities[0] && !capabilities[1])) return {};
    std::optional<JdwpFieldWatch> result;
    for (const auto& field : c.InstanceFields(object)) if (field.name == name) {
        if (result) return {}; // hidden inherited member: never select by accident
        result = JdwpFieldWatch{field.declaring_type, field.id, object, capabilities[1] != 0, capabilities[0] != 0, true};
    }
    return result;
}
uint32_t JdwpSession::WatchField(const JdwpFieldWatch& field, bool write) {
    if (!field.type || !field.field || !field.object || !field.instance || (write ? !field.write : !field.read))
        throw std::runtime_error("JDWP VM cannot watch this instance field");
    auto& c = *connection_; std::string args;
    AppendId(args, write ? 21 : 20, 1); AppendId(args, 2, 1); AppendId(args, 2, 4);
    AppendId(args, 9, 1); AppendId(args, field.type, c.type_size); AppendId(args, field.field, c.field_size);
    AppendId(args, 11, 1); AppendId(args, field.object, c.object_size);
    const auto reply = c.Request(1, 15, args); std::string_view data(reply); return ReadInt(data);
}

std::vector<JdwpLocation> JdwpSession::ResolveLine(std::wstring_view signature, unsigned line) {
    auto& c = *connection_;
    const auto text = encode_text(signature, Encoding::Utf8);
    std::string args; AppendId(args, text.size(), 4); args += text;
    auto reply = c.Request(2, 1, args); std::string_view classes(reply);
    const auto count = ReadInt(classes);
    std::vector<JdwpLocation> result;
    for (uint32_t i = 0; i < count; ++i) {
        const auto tag = static_cast<unsigned>(ReadId(classes, 1));
        const auto type = ReadId(classes, c.type_size); const auto status = ReadInt(classes);
        if (!(status & 2)) continue;
        std::string type_args; AppendId(type_args, type, c.type_size);
        auto methods_reply = c.Request(5, 2, type_args); std::string_view methods(methods_reply);
        const auto n = ReadInt(methods);
        for (uint32_t j = 0; j < n; ++j) {
            const auto method = ReadId(methods, c.method_size); ReadString(methods); ReadString(methods); const auto flags = ReadInt(methods);
            if (flags & 0x500) continue;
            auto method_args = type_args; AppendId(method_args, method, c.method_size);
            try {
                auto table_reply = c.Request(1, 6, method_args); std::string_view table(table_reply);
                ReadId(table, 8); ReadId(table, 8); const auto entries = ReadInt(table);
                for (uint32_t k = 0; k < entries; ++k) {
                    const auto index = ReadId(table, 8); const auto number = ReadInt(table);
                    if (number == line) result.push_back({tag, type, method, index});
                }
            } catch (const std::exception&) {}
        }
    }
    return result;
}
std::optional<std::string> JdwpSession::TakeCompositePayload() {
    auto& c = *connection_;
    if (c.transport_failed) throw JdwpTransportError("JDWP transport is no longer synchronized");
    if (c.events.empty()) {
        auto packet = c.ReadPacket(nullptr);
        if (packet) c.Queue(std::move(*packet));
    }
    if (c.events.empty()) return {};
    auto payload = std::move(c.events.front()); c.events.pop_front();
    return payload;
}
std::vector<JdwpEvent> JdwpSession::PollEvents() {
    auto& c = *connection_;
    auto payload = TakeCompositePayload();
    if (!payload) return {};
    std::string_view data(*payload);
    const auto policy = static_cast<unsigned>(ReadId(data, 1)); const auto count = ReadInt(data);
    if (policy > 2 || count > 65536) throw std::runtime_error("Invalid JDWP composite event");
    std::vector<JdwpEvent> result;
    const auto tagged_object = [&] { ReadId(data, 1); ReadId(data, c.object_size); };
    const auto value = [&] {
        const auto tag = ReadId(data, 1);
        switch (tag) {
        case 'B': case 'Z': ReadId(data, 1); break;
        case 'C': case 'S': ReadId(data, 2); break;
        case 'F': case 'I': ReadId(data, 4); break;
        case 'D': case 'J': ReadId(data, 8); break;
        case 'V': break;
        default: ReadId(data, c.object_size); break;
        }
    };
    for (uint32_t i = 0; i < count; ++i) {
        JdwpEvent e; e.policy = policy; e.kind = static_cast<unsigned>(ReadId(data, 1)); e.request = ReadInt(data);
        switch (e.kind) {
        case 1: case 2: case 40: case 41: e.thread = ReadId(data, c.object_size); e.location = c.Location(data); break;
        case 42: e.thread = ReadId(data, c.object_size); e.location = c.Location(data); value(); break;
        case 4: e.thread = ReadId(data, c.object_size); e.location = c.Location(data); ReadId(data, 1); e.exception = ReadId(data, c.object_size); e.catch_location = c.Location(data); break;
        case 6: case 7: case 90: e.thread = ReadId(data, c.object_size); break;
        case 8: e.thread = ReadId(data, c.object_size); e.location.tag = static_cast<unsigned>(ReadId(data, 1)); e.location.type = ReadId(data, c.type_size); e.signature = ReadString(data); ReadInt(data); break;
        case 9: e.signature = ReadString(data); break;
        case 20: case 21: e.thread = ReadId(data, c.object_size); e.location = c.Location(data); ReadId(data, 1); ReadId(data, c.type_size); ReadId(data, c.field_size); tagged_object(); if (e.kind == 21) value(); break;
        case 43: case 44: case 45: case 46: e.thread = ReadId(data, c.object_size); tagged_object(); e.location = c.Location(data); if (e.kind == 45) ReadId(data, 8); if (e.kind == 46) ReadId(data, 1); break;
        case 99: break;
        default: throw std::runtime_error("Unsupported JDWP event kind " + std::to_string(e.kind));
        }
        result.push_back(std::move(e));
    }
    if (!data.empty()) throw std::runtime_error("Unexpected JDWP event data");
    return result;
}

struct JdwpListener::State {
    Winsock winsock;
    SocketHandle handle;
    unsigned short port = 0;
};
JdwpListener::JdwpListener() : state_(std::make_unique<State>()) {
    auto s = state_->handle.socket;
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
    const int exclusive = 1;
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive))) throw std::runtime_error("Could not protect JDWP listener");
#endif
    int size = sizeof(address);
    if (s == INVALID_SOCKET || bind(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(s, 4) || getsockname(s, reinterpret_cast<sockaddr*>(&address), &size)) throw std::runtime_error("Could not open private debugger listener");
    state_->port = ntohs(address.sin_port);
}
JdwpListener::~JdwpListener() = default;
unsigned short JdwpListener::Port() const { return state_->port; }
std::unique_ptr<JdwpSession> JdwpListener::Poll(unsigned long expected_pid) {
    auto s = state_->handle.socket; fd_set readers{}; FD_SET(s, &readers); timeval timeout{};
    auto ready = select(0, &readers, nullptr, nullptr, &timeout);
    if (ready < 0) throw std::runtime_error("JDWP listener failed");
    if (!ready) return {};
    SocketHandle peer; if (peer.socket != INVALID_SOCKET) closesocket(peer.socket);
    sockaddr_in remote{};
#ifdef _WIN32
    int size = sizeof(remote);
#else
    socklen_t size = sizeof(remote);
#endif
    peer.socket = accept(s, reinterpret_cast<sockaddr*>(&remote), &size);
    if (peer.socket == INVALID_SOCKET) throw std::runtime_error("JDWP accept failed");
#ifdef _WIN32
    if (expected_pid) {
        DWORD bytes = 0; GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (!bytes || bytes > 16*1024*1024) throw std::runtime_error("Could not verify JDWP peer process");
        std::vector<unsigned char> table(bytes);
        if (GetExtendedTcpTable(table.data(), &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) != NO_ERROR) throw std::runtime_error("Could not verify JDWP peer process");
        auto* rows = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(table.data()); bool verified = false;
        for (DWORD i = 0; i < rows->dwNumEntries; ++i) { const auto& r = rows->table[i]; if (r.dwState == MIB_TCP_STATE_ESTAB && r.dwOwningPid == expected_pid && r.dwLocalAddr == remote.sin_addr.s_addr && static_cast<unsigned short>(r.dwLocalPort) == remote.sin_port && r.dwRemoteAddr == htonl(INADDR_LOOPBACK) && static_cast<unsigned short>(r.dwRemotePort) == htons(state_->port)) { verified = true; break; } }
        if (!verified) throw std::runtime_error("Rejected JDWP peer not owned by launched process");
    }
#else
    (void)expected_pid;
#endif
    return std::unique_ptr<JdwpSession>(new JdwpSession(std::make_unique<JdwpSession::Connection>(peer)));
}

Value::Object ReadJdwpVersion(unsigned short port) {
    return JdwpSession(port).Version();
}

} // namespace winand::devtools
