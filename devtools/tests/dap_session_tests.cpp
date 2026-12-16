#include <winsock2.h>
#include <windows.h>

#include "json.h"

#include <algorithm>
#include <set>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using winand::Value;
using Object = Value::Object;
using Array = Value::Array;
using namespace std::chrono_literals;

namespace {

void Check(bool condition, const char* message,
           std::source_location location = std::source_location::current()) {
    if (!condition) throw std::runtime_error(std::string(message) + " (line " +
        std::to_string(location.line()) + ")");
}

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { Reset(); }
    void Reset(HANDLE handle = nullptr) {
        if (value && value != INVALID_HANDLE_VALUE) ::CloseHandle(value);
        value = handle;
    }
};

struct Socket {
    SOCKET value = INVALID_SOCKET;
    Socket() = default;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (value != INVALID_SOCKET) ::closesocket(value); }
};

struct Winsock {
    Winsock() { WSADATA data{}; Check(::WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup"); }
    ~Winsock() { ::WSACleanup(); }
};

const Value& Field(const Value& value, Value::PathInit path) {
    const auto* field = value.lookup(path);
    Check(field != nullptr, "Missing JSON field");
    return *field;
}
const Array& Items(const Value& value, Value::PathInit path) {
    return std::get<Array>(Field(value, path).data);
}
std::wstring String(const Value& value, Value::PathInit path) { return value.string(path).value(); }
double Number(const Value& value, Value::PathInit path) { return value.number(path).value(); }
bool Boolean(const Value& value, Value::PathInit path) { return value.boolean(path).value(); }
Value Text(std::wstring_view value) { return Value{std::wstring(value)}; }

void Pipe(Handle& reader, Handle& writer, bool child_reads) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Check(::CreatePipe(&reader.value, &writer.value, &security, 0) != FALSE, "CreatePipe");
    Check(::SetHandleInformation(child_reads ? writer.value : reader.value,
        HANDLE_FLAG_INHERIT, 0) != FALSE, "SetHandleInformation");
}

void SendSocket(SOCKET socket, std::string_view bytes) {
    while (!bytes.empty()) {
        const int sent = ::send(socket, bytes.data(), static_cast<int>((std::min)(bytes.size(), size_t{65536})), 0);
        Check(sent > 0, "Socket send");
        bytes.remove_prefix(sent);
    }
}

void SocketTimeout(SOCKET socket) {
    const DWORD timeout = 5000;
    Check(::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0,
        "Socket receive timeout");
    Check(::setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0,
        "Socket send timeout");
}

std::string ReceiveSocket(SOCKET socket, size_t size) {
    std::string result(size, '\0');
    size_t read = 0;
    while (read < size) {
        const int count = ::recv(socket, result.data() + read, static_cast<int>(size - read), 0);
        Check(count > 0, "Socket receive");
        read += count;
    }
    return result;
}

class DapSession {
public:
    DapSession(const std::filesystem::path& adapter, bool tcp, std::chrono::seconds timeout = 15s, const std::filesystem::path& worker = {}) : timeout_(timeout) {
        Handle input, output, errors;
        Pipe(input, writer_, true);
        Pipe(reader_, output, false);
        Pipe(errors_, errors, false);
        job_.Reset(::CreateJobObjectW(nullptr, nullptr));
        Check(job_.value != nullptr, "CreateJobObject");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        Check(::SetInformationJobObject(job_.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE,
            "SetInformationJobObject");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = input.value;
        startup.hStdOutput = output.value;
        startup.hStdError = errors.value;
        PROCESS_INFORMATION process{};
        auto command = L"\"" + adapter.wstring() + L"\"" + (tcp ? L" --tcp 0" : L"");
        if (!worker.empty()) command += L" --lldb \"" + worker.wstring() + L"\"";
        Check(::CreateProcessW(adapter.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &process) != FALSE, "CreateProcess adapter");
        process_.Reset(process.hProcess);
        Handle thread(process.hThread);
        if (!::AssignProcessToJobObject(job_.value, process_.value)) {
            ::TerminateProcess(process_.value, 1);
            throw std::runtime_error("AssignProcessToJobObject");
        }
        Check(::ResumeThread(thread.value) != DWORD(-1), "ResumeThread");
        input.Reset(); output.Reset(); errors.Reset();
        if (tcp) {
            std::string banner;
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (banner.find('\n') == banner.npos) {
                Check(std::chrono::steady_clock::now() < deadline && banner.size() < 4096, "DAP TCP banner timeout");
                banner += ReadPipe(errors_.value);
                if (banner.find('\n') == banner.npos) ::Sleep(5);
            }
            constexpr std::string_view prefix = "DAP listening on 127.0.0.1:";
            Check(banner.starts_with(prefix), "Unexpected DAP TCP banner");
            unsigned port = 0;
            auto end = banner.data() + banner.find('\n');
            auto parsed = std::from_chars(banner.data() + prefix.size(), end, port);
            Check(parsed.ec == std::errc{} && port && port <= 65535, "Invalid DAP port");
            peer_.value = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            Check(peer_.value != INVALID_SOCKET, "DAP socket");
            SocketTimeout(peer_.value);
            sockaddr_in address{};
            address.sin_family = AF_INET; address.sin_port = htons(static_cast<unsigned short>(port));
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Check(::connect(peer_.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
                "Connect DAP TCP");
        }
    }

    Value Call(std::wstring_view command, Object arguments = {}) {
        const auto id = ++sequence_;
        SendMessage(Object{{L"seq",Value{id}}, {L"type",Text(L"request")}, {L"command",Text(command)},
            {L"arguments",Value{std::move(arguments)}}});
        Value response;
        try {
            response = Take([&](const Value& value) {
                return value.string({L"type"}) == L"response" &&
                    value.number({L"request_seq"}) == id;
            });
        } catch (const std::exception& failure) {
            throw std::runtime_error("DAP command '" +
                winand::encode_text(command, winand::Encoding::Utf8) +
                "' did not reply: " + failure.what());
        }
        if (!Boolean(response, {L"success"})) throw std::runtime_error(winand::encode_text(
            std::wstring(command) + L": " + winand::JsonSerializer::Serialize(response), winand::Encoding::Utf8));
        if (const auto* body = response.lookup({L"body"})) return *body;
        return Value{Object{}};
    }

    void EnableReverseFixture() { reverse_fixture_ = true; }
    double ReverseId() const noexcept { return reverse_id_; }
    Value Event(std::wstring_view name) {
        try {
            return Take([&](const Value& value) {
                return value.string({L"type"}) == L"event" &&
                    value.string({L"event"}) == name;
            });
        } catch (const std::exception& failure) {
            auto detail = std::string("Timed out waiting for DAP event '") +
                winand::encode_text(name, winand::Encoding::Utf8) + "': " + failure.what();
            for (const auto& pending : pending_)
                detail += "\npending: " + winand::encode_text(
                    winand::JsonSerializer::Serialize(pending), winand::Encoding::Utf8);
            if (!buffered_.empty()) detail += "\nbuffered: " + buffered_;
            throw std::runtime_error(std::move(detail));
        }
    }
    Value NextEvent(std::chrono::seconds timeout = 0s) {
        return Take([](const Value& value) { return value.string({L"type"}) == L"event"; }, timeout);
    }
    void Initialize(bool worker_omits_initialized = false) {
        Object arguments{{L"adapterID", Text(L"winand")},
            {L"linesStartAt1", Value{true}}, {L"columnsStartAt1", Value{true}},
            {L"pathFormat", Text(L"path")}};
        if (worker_omits_initialized) arguments.emplace(L"clientID", Text(L"omit-initialized"));
        const auto caps = Call(L"initialize", std::move(arguments));
        Check(Boolean(caps, {L"supportsExceptionInfoRequest"}), "Exception support");
        Event(L"initialized");
    }
    double Launch(const std::filesystem::path& program, bool native, bool entry, bool mixed = false) {
        const auto launch = Call(L"launch", {{L"program", Text(std::filesystem::absolute(program).wstring())},
            {L"noDebug", Value{!native}}, {L"stopOnEntry", Value{entry}}, {L"mixedDebug", Value{mixed}}});
        const auto pid = Number(launch, {L"pid"});
        Check(Number(Event(L"process"), {L"body", L"systemProcessId"}) == pid, "Process event PID");
        return pid;
    }
    double Stop(std::wstring_view reason, bool ignore_initial_loader_breakpoint = false,
                bool accept_initial_loader_breakpoint_as_entry = false) {
        Value event;
        for (;;) {
            event = Take([](const Value& value) {
                if (value.string({L"type"}) != L"event") return false;
                const auto name = value.string({L"event"});
                return name == L"stopped" || name == L"exited" || name == L"terminated";
            });
            if (!ignore_initial_loader_breakpoint ||
                String(event, {L"event"}) != L"stopped" ||
                String(event, {L"body", L"reason"}) != L"exception" ||
                !String(event, {L"body", L"description"}).starts_with(L"Exception 0x80000003"))
                break;
            const auto thread = Number(event, {L"body", L"threadId"});
            const auto frames = Items(Call(L"stackTrace", {{L"threadId", Value{thread}}}),
                                      {L"stackFrames"});
            const bool loader_breakpoint = !frames.empty() &&
                String(frames.front(), {L"name"}) == L"RtlFindSetBitsAndClearEx" &&
                String(frames.front(), {L"source", L"path"}).find(L"\\ntdll") !=
                    std::wstring::npos;
            if (!loader_breakpoint) break;
            if (accept_initial_loader_breakpoint_as_entry && reason == L"entry")
                return thread;
            Call(L"continue", {{L"threadId", Value{thread}}});
        }
        if (String(event, {L"event"}) != L"stopped") {
            auto detail = winand::JsonSerializer::Serialize(event);
            for (const auto& pending : pending_) {
                if (pending.string({L"type"}) == L"event" &&
                    pending.string({L"event"}) == L"output") {
                    detail += L"\noutput: " + pending.string({L"body", L"output"}).value_or(L"");
                }
            }
            throw std::runtime_error("Target ended before debugger stop: " +
                winand::encode_text(detail, winand::Encoding::Utf8));
        }
        if (String(event, {L"body", L"reason"}) != reason) {
            auto detail = winand::JsonSerializer::Serialize(event);
            const auto thread = Number(event, {L"body", L"threadId"});
            if (thread > 0) {
                try {
                    const auto stack = Call(L"stackTrace", {{L"threadId", Value{thread}}});
                    detail += L"\nstackTrace: " + winand::JsonSerializer::Serialize(stack);
                    const auto frames = Items(stack, {L"stackFrames"});
                    if (!frames.empty()) {
                        if (const auto address = frames.front().string({L"instructionPointerReference"})) {
                            const auto code = Call(L"disassemble", {{L"memoryReference", Text(*address)},
                                {L"instructionOffset", Value{-4.0}}, {L"instructionCount", Value{8.0}},
                                {L"resolveSymbols", Value{true}}});
                            detail += L"\ndisassemble: " + winand::JsonSerializer::Serialize(code);
                        }
                    }
                } catch (const std::exception& failure) {
                    detail += L"\nstackTrace failed: " + winand::decode_text(failure.what());
                }
                try {
                    const auto exception = Call(L"exceptionInfo", {{L"threadId", Value{thread}}});
                    detail += L"\nexceptionInfo: " + winand::JsonSerializer::Serialize(exception);
                } catch (const std::exception& failure) {
                    detail += L"\nexceptionInfo failed: " + winand::decode_text(failure.what());
                }
            }
            throw std::runtime_error("Unexpected stop event: " +
                winand::encode_text(detail, winand::Encoding::Utf8));
        }
        return Number(event, {L"body", L"threadId"});
    }
    Array Stack(double thread) { return Items(Call(L"stackTrace", {{L"threadId", Value{thread}}}), {L"stackFrames"}); }
    void Finish() {
        Call(L"disconnect");
        Check(::WaitForSingleObject(process_.value, 5000) == WAIT_OBJECT_0, "Adapter exit timeout");
        DWORD code = 0;
        Check(::GetExitCodeProcess(process_.value, &code) != FALSE, "Read adapter exit status");
        if (code) {
            std::cerr << "Adapter exit code: 0x" << std::hex << code << std::dec << "\n";
            DWORD available = 0;
            while (::PeekNamedPipe(errors_.value, nullptr, 0, nullptr, &available, nullptr) && available)
                std::cerr << ReadPipe(errors_.value);
            throw std::runtime_error("Adapter exit status");
        }
        if (peer_.value != INVALID_SOCKET) {
            DWORD available = 0;
            Check(!::PeekNamedPipe(reader_.value, nullptr, 0, nullptr, &available, nullptr) || !available,
                "TCP adapter wrote to stdout");
        }
    }

private:
    void SendMessage(Object fields) {
        const auto json = winand::encode_text(winand::JsonSerializer::Serialize(Value{std::move(fields)},0),winand::Encoding::Utf8);
        const auto frame = "Content-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
        if (peer_.value != INVALID_SOCKET) SendSocket(peer_.value,frame);
        else {
            DWORD written = 0;
            Check(::WriteFile(writer_.value,frame.data(),static_cast<DWORD>(frame.size()),&written,nullptr) && written == frame.size(),"Write DAP frame");
        }
    }
    static std::string ReadPipe(HANDLE pipe) {
        DWORD available = 0;
        Check(::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) != FALSE, "DAP pipe closed");
        if (!available) return {};
        char bytes[8192]; DWORD count = 0;
        Check(::ReadFile(pipe, bytes, (std::min)(available, static_cast<DWORD>(sizeof(bytes))), &count, nullptr) != FALSE,
            "Read DAP pipe");
        return std::string(bytes, count);
    }
    template<class Predicate> Value Take(Predicate predicate, std::chrono::seconds timeout = 0s) {
        const auto deadline = std::chrono::steady_clock::now() + (timeout > 0s ? timeout : timeout_);
        for (;;) {
            const auto match = std::find_if(pending_.begin(), pending_.end(), predicate);
            if (match != pending_.end()) { auto result = std::move(*match); pending_.erase(match); return result; }
            Check(std::chrono::steady_clock::now() < deadline, "DAP message timeout");
            Check(pending_.size() < 4096, "Too many queued DAP events");
            if (auto message = ReadFrame()) {
                if (reverse_fixture_ && message->string({L"type"}) == L"request") {
                    Check(message->string({L"command"}) == L"runInTerminal", "Unexpected mock reverse request");
                    reverse_id_ = Number(*message,{L"seq"});
                    SendMessage(Object{{L"seq",Value{++sequence_}}, {L"type",Text(L"response")},
                        {L"request_seq",Value{reverse_id_}}, {L"command",Text(L"runInTerminal")}, {L"success",Value{true}}});
                } else pending_.push_back(std::move(*message));
            }
            else ::Sleep(5);
        }
    }
    std::optional<Value> ReadFrame() {
        if (auto frame = ParseFrame()) return frame;
        if (peer_.value == INVALID_SOCKET) buffered_ += ReadPipe(reader_.value);
        else {
            fd_set readers{}; FD_SET(peer_.value, &readers); timeval timeout{};
            const int ready = ::select(0, &readers, nullptr, nullptr, &timeout);
            Check(ready >= 0, "DAP select");
            if (ready) { char bytes[8192]; const int count = ::recv(peer_.value, bytes, sizeof(bytes), 0);
                Check(count > 0, "DAP TCP closed"); buffered_.append(bytes, count); }
        }
        return ParseFrame();
    }
    std::optional<Value> ParseFrame() {
        const auto split = buffered_.find("\r\n\r\n");
        if (split == buffered_.npos) { Check(buffered_.size() < 4096, "DAP header too large"); return {}; }
        constexpr std::string_view prefix = "Content-Length: ";
        Check(buffered_.starts_with(prefix), "DAP header prefix");
        size_t length = 0;
        auto parsed = std::from_chars(buffered_.data() + prefix.size(), buffered_.data() + split, length);
        Check(parsed.ec == std::errc{} && parsed.ptr == buffered_.data() + split && length && length <= 1024 * 1024,
            "DAP content length");
        if (buffered_.size() - split - 4 < length) return {};
        auto result = winand::JsonDeserializer::Deserialize(winand::utf16(std::string_view(buffered_).substr(split + 4, length)));
        buffered_.erase(0, split + 4 + length);
        return result;
    }
    Handle job_, process_, reader_, writer_, errors_;
    Socket peer_;
    std::chrono::seconds timeout_;
    double sequence_ = 0, reverse_id_ = 0;
    bool reverse_fixture_ = false;
    std::string buffered_;
    Array pending_;
};

void Append(std::string& bytes, uint64_t value, unsigned size = 4) {
    while (size) bytes.push_back(static_cast<char>(value >> (--size * 8)));
}
uint32_t ReadInt(std::string_view bytes) {
    Check(bytes.size() >= 4, "JDWP truncated int");
    uint32_t result = 0;
    for (unsigned char byte : bytes.substr(0, 4)) result = (result << 8) | byte;
    return result;
}
void WireString(std::string& bytes, std::string_view text) { Append(bytes, text.size()); bytes += text; }

class JdwpFixture {
public:
    explicit JdwpFixture(bool interactive) {
        listener_.value = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        Check(listener_.value != INVALID_SOCKET, "JDWP fixture socket");
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Check(::bind(listener_.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
            ::listen(listener_.value, 1) == 0, "JDWP fixture bind");
        int size = sizeof(address);
        Check(::getsockname(listener_.value, reinterpret_cast<sockaddr*>(&address), &size) == 0, "JDWP fixture port");
        port_ = ntohs(address.sin_port);
        serving_ = std::async(std::launch::async, [this, interactive] { Serve(interactive); });
    }
    double Port() const { return port_; }
    void Finish() { serving_.get(); }
private:
    void Serve(bool interactive) {
        fd_set readers{}; FD_SET(listener_.value, &readers); timeval timeout{5, 0};
        Check(::select(0, &readers, nullptr, nullptr, &timeout) == 1, "JDWP fixture accept timeout");
        Socket peer; peer.value = ::accept(listener_.value, nullptr, nullptr);
        Check(peer.value != INVALID_SOCKET, "JDWP fixture accept");
        SocketTimeout(peer.value);
        Check(ReceiveSocket(peer.value, 14) == "JDWP-Handshake", "JDWP handshake");
        SendSocket(peer.value, "JDWP-Handshake");
        uint32_t sequence = 0;
        bool suspended = false, exception = false;
        for (unsigned packets = 0; packets < 100; ++packets) {
            auto header = ReceiveSocket(peer.value, 11);
            const auto length = ReadInt(header), id = ReadInt(std::string_view(header).substr(4));
            Check(length >= 11 && length < 65536 && id == ++sequence && header[8] == 0, "JDWP packet header");
            auto args = ReceiveSocket(peer.value, length - 11);
            const auto set = static_cast<unsigned char>(header[9]), op = static_cast<unsigned char>(header[10]);
            std::string result;
            unsigned error = 0;
            if (set == 1 && op == 7) {
                Check(sequence == 1 && args.empty(), "JDWP IDSizes first");
                // An ART telemetry packet may arrive before a command reply.
                std::string telemetry;
                Append(telemetry, 19);
                Append(telemetry, 0x12345678);
                Append(telemetry, 0, 1);
                Append(telemetry, 199, 1);
                Append(telemetry, 1, 1);
                telemetry += "TEST";
                Append(telemetry, 0);
                SendSocket(peer.value, telemetry);
                for (int i = 0; i < 5; ++i) Append(result, 8);
            }
            else if (set == 1 && op == 1) { Check(sequence == 2 && args.empty(), "JDWP Version second");
                WireString(result, "Fixture debugger"); Append(result, 1); Append(result, 8); WireString(result, "17"); WireString(result, "Fixture VM"); }
            else if (interactive && set == 15 && op == 1) {
                std::string expected; Append(expected, 4, 1); Append(expected, 2, 1); Append(expected, 1);
                Append(expected, 8, 1); Append(expected, 0, 8); Append(expected, 0, 1); Append(expected, 1, 1);
                Check(args == expected, "JDWP uncaught-only exception modifier"); exception = true; Append(result, 7);
            } else if (interactive && set == 1 && op == 4) { Append(result, 1); Append(result, 0x123, 8); }
            else if (interactive && set == 11 && op == 1) { std::string expected; Append(expected, 0x123, 8); Check(args == expected, "JDWP thread name ID"); WireString(result, "Fixture thread"); }
            else if (interactive && set == 1 && op == 8) { Check(!suspended, "Double suspension"); suspended = true; }
            else if (interactive && set == 1 && op == 9) { Check(suspended, "Resume without suspend"); suspended = false; }
            else if (interactive && set == 11 && op == 6) {
                std::string expected; Append(expected, 0x123, 8); Append(expected, 0); Append(expected, 0xffffffff);
                Check(suspended && args == expected, "JDWP stack request");
                Append(result, 1); Append(result, 0x42, 8); Append(result, 1, 1); Append(result, 0x11, 8); Append(result, 0x22, 8); Append(result, 0x33, 8);
            } else if (interactive && set == 2 && op == 1) WireString(result, "LFixture;");
            else if (interactive && set == 2 && op == 7) WireString(result, "Fixture.java");
            else if (interactive && set == 2 && op == 5) { Append(result, 1); Append(result, 0x22, 8); WireString(result, "run"); WireString(result, "()V"); Append(result, 0); }
            else if (interactive && set == 6 && op == 1) { Append(result, 0, 8); Append(result, 0xff, 8); Append(result, 1); Append(result, 0x30, 8); Append(result, 12); }
            else if (interactive && set == 1 && op == 6) { Check(exception && !suspended, "JDWP dispose before resume"); }
            else { error = 99; throw std::runtime_error("Unexpected JDWP command " + std::to_string(set) + ":" + std::to_string(op)); }
            std::string reply; Append(reply, 11 + result.size()); Append(reply, id); Append(reply, 0x80, 1); Append(reply, error, 2); reply += result;
            SendSocket(peer.value, reply);
            if ((!interactive && set == 1 && op == 1) || (interactive && set == 1 && op == 6)) return;
        }
        throw std::runtime_error("JDWP fixture packet limit");
    }
    Socket listener_;
    unsigned short port_ = 0;
    std::future<void> serving_;
};

void JavaProtocol(const std::filesystem::path& adapter, bool tcp) {
    // Version-only and interactive connections use the current negotiated ID sizes.
    DapSession session(adapter, tcp); session.Initialize();
    {
        JdwpFixture fixture(false);
        const auto version = session.Call(L"winand/jdwpVersion", {{L"port", Value{fixture.Port()}}});
        Check(String(version, {L"vmName"}) == L"Fixture VM" && Number(version, {L"jdwpMajor"}) == 1 &&
            Number(version, {L"jdwpMinor"}) == 8 && String(version, {L"vmVersion"}) == L"17" &&
            String(version, {L"description"}) == L"Fixture debugger", "JDWP Version");
        fixture.Finish();
    }
    JdwpFixture fixture(true);
    Check(Number(session.Call(L"winand/attachJava", {{L"port", Value{fixture.Port()}}}), {L"jdwpMajor"}) == 1, "JDWP attach");
    Check(Boolean(session.Call(L"winand/suspendJava"), {L"suspended"}), "Java suspend");
    const auto threads = Items(session.Call(L"winand/javaThreads"), {L"threads"});
    Check(threads.size() == 1 && String(threads[0], {L"id"}) == L"0x123" && String(threads[0], {L"name"}) == L"Fixture thread", "Java threads");
    const auto frames = Items(session.Call(L"winand/javaStack", {{L"threadId", Text(L"0x123")}}), {L"frames"});
    Check(frames.size() == 1 && String(frames[0], {L"id"}) == L"0x42" && String(frames[0], {L"typeId"}) == L"0x11" &&
        String(frames[0], {L"methodId"}) == L"0x22" && String(frames[0], {L"codeIndex"}) == L"0x33" &&
        String(frames[0], {L"name"}) == L"LFixture;.run" && Number(frames[0], {L"line"}) == 12, "Java source stack");
    Check(!Boolean(session.Call(L"winand/resumeJava"), {L"suspended"}), "Java resume");
    session.Finish(); fixture.Finish();
}

DWORD SourceLine(const std::filesystem::path& source, std::string_view marker) {
    std::ifstream file(source);
    Check(static_cast<bool>(file), "Open source fixture");
    DWORD number = 0;
    for (std::string line; std::getline(file, line);) { ++number; if (line.find(marker) != line.npos) return number; }
    throw std::runtime_error("Fixture source marker not found");
}
Object Breakpoint(const std::filesystem::path& source, DWORD line = 0) {
    return {{L"source", Value{Object{{L"path", Text(std::filesystem::absolute(source).wstring())}}}},
        {L"breakpoints", Value{line ? Array{Value{Object{{L"line", Value{double(line)}}}}} : Array{}}}};
}
Object Thread(double thread) { return {{L"threadId", Value{thread}}}; }

void NativeInstruction(DapSession& session, double thread, const std::filesystem::path& adapter) {
    const auto threads = Items(session.Call(L"threads"), {L"threads"});
    Check(std::any_of(threads.begin(), threads.end(), [&](const auto& item) { return item.number({L"id"}) == thread; }), "Native thread enumeration");
    const auto first = session.Stack(thread).at(0);
    const auto scopes = Items(session.Call(L"scopes", {{L"frameId", Field(first, {L"id"})}}), {L"scopes"});
    const auto registers = std::find_if(scopes.begin(), scopes.end(), [](const auto& s) { return s.string({L"name"}) == L"Registers"; });
    Check(registers != scopes.end(), "Registers scope");
    const auto values = Items(session.Call(L"variables", {{L"variablesReference", Field(*registers, {L"variablesReference"})}}), {L"variables"});
    const auto ip = String(first, {L"instructionPointerReference"});
    Check(std::any_of(values.begin(), values.end(), [&](const auto& v) { return v.string({L"name"}) == L"rip" && v.string({L"value"}) == ip; }), "RIP register");
    Check(String(session.Call(L"evaluate", {{L"frameId", Field(first, {L"id"})}, {L"expression", Text(L"$rip")}}), {L"result"}) == ip, "RIP evaluate");
    if (::GetEnvironmentVariableW(L"WINAND_LLVM_DISASSEMBLER", nullptr, 0) || std::filesystem::is_regular_file(adapter.parent_path() / L"LLVM-C.dll")) {
        const auto instructions = Items(session.Call(L"disassemble", {{L"memoryReference", Text(ip)}, {L"instructionCount", Value{3.0}}}), {L"instructions"});
        Check(instructions.size() == 3 && String(instructions[0], {L"address"}) == ip, "Disassembly range");
        for (const auto& instruction : instructions) Check(String(instruction, {L"instruction"}) != L"<unavailable>", "Decoded instruction");
    }
    session.Call(L"next", {{L"threadId", Value{thread}}, {L"granularity", Text(L"instruction")}});
    Check(session.Stop(L"step") == thread, "Instruction step thread");
    const auto next = String(session.Stack(thread).at(0), {L"instructionPointerReference"});
    Check(next != ip, "Instruction step changed RIP");
    const auto installed = session.Call(L"setInstructionBreakpoints", {{L"breakpoints", Value{Array{Value{Object{{L"instructionReference", Text(next)}}}}}}});
    Check(Boolean(Items(installed, {L"breakpoints"}).at(0), {L"verified"}), "Hardware breakpoint installed");
    session.Call(L"continue", Thread(thread));
    // Both native breakpoint kinds are reported as "breakpoint" by V2.
    Check(session.Stop(L"breakpoint") == thread, "Hardware breakpoint hit");
    Check(String(session.Stack(thread).at(0), {L"instructionPointerReference"}) == next, "Hardware breakpoint address");
    Check(Items(session.Call(L"setInstructionBreakpoints", {{L"breakpoints", Value{Array{}}}}), {L"breakpoints"}).empty(), "Hardware breakpoint removed");
}

void Diagnostic(const std::filesystem::path& adapter, const std::filesystem::path& program,
                const std::filesystem::path& source, bool native, bool tcp, std::wstring_view expected) {
    DapSession session(adapter, tcp, 120s); session.Initialize();
    const bool fixture = program.stem() == L"winand_devtools_diagnostic_fixture";
    if (native) {
        const auto pending = session.Call(L"setBreakpoints", Breakpoint(source, SourceLine(source, "Launching diagnostic fixture")));
        Check(!Boolean(Items(pending, {L"breakpoints"}).at(0), {L"verified"}), "Pending source breakpoint");
    }
    const auto pid = session.Launch(program, native, native);
    session.Call(L"configurationDone");
    if (native) {
        Check(Boolean(session.Event(L"breakpoint"), {L"body", L"breakpoint", L"verified"}), "PDB resolved source breakpoint");
        const auto thread = session.Stop(L"entry");
        NativeInstruction(session, thread, adapter);
        session.Call(L"continue", Thread(thread));
        const auto hit = session.Stop(L"breakpoint");
        Check(Number(session.Stack(hit).at(0), {L"line"}) == SourceLine(source, "Launching diagnostic fixture"), "PDB source line");
        Check(Items(session.Call(L"setBreakpoints", Breakpoint(source)), {L"breakpoints"}).empty(), "Source breakpoint removed");
        session.Call(L"continue", Thread(hit));
    }
    std::wstring output; std::optional<double> exit;
    for (;;) {
        const auto event = session.NextEvent(); const auto name = String(event, {L"event"});
        if (name == L"output") { Check(!exit, "Output after exit"); output += String(event, {L"body", L"output"}); }
        else if (name == L"exited") { Check(!exit, "Duplicate exit"); exit = Number(event, {L"body", L"exitCode"}); }
        else if (name == L"terminated") break;
        else if (name != L"continued") throw std::runtime_error("Unexpected diagnostic event");
    }
    Check(exit.has_value() && !output.empty(), "Diagnostic output and exit");
    if (fixture) Check(*exit == 23 && output == L"Launching diagnostic fixture\r\nDiagnostic fixture completed.\r\n[WinAnd fixture] Fixture completed\r\n", "Fixture output and exit");
    const auto capture = session.Call(L"winand/readSessionEvents");
    Check(!Boolean(capture, {L"running"}) && !Boolean(capture, {L"truncated"}) && Number(capture, {L"exitCode"}) == *exit, "Session status");
    const auto& events = Items(capture, {L"events"});
    Check(!events.empty(), "Structured events");
    const Value* failure = nullptr; bool matched = expected.empty();
    for (size_t index = 0; index < events.size(); ++index) {
        const auto& event = events[index];
        Check(Number(event, {L"sequence"}) == double(index + 1) && Number(event, {L"protocolVersion"}) == 1 &&
            String(event, {L"sessionId"}) == String(capture, {L"sessionId"}) && Number(event, {L"processId"}) == pid &&
            Number(event, {L"threadId"}) > 0 && String(event, {L"timestamp"}).ends_with(L"Z"), "Diagnostic event fields");
        if (!failure && event.string({L"severity"}) == L"error") failure = &event;
        if (event.string({L"event"}) == expected) matched = true;
    }
    Check(matched && failure, "Expected failure event");
    Check(Field(capture, {L"firstFailure"}).serialize(0) == failure->serialize(0), "First failure");
    Check(Items(session.Call(L"winand/readSessionEvents", {{L"offset", Field(capture, {L"nextOffset"})}}), {L"events"}).empty(), "Session pagination");
    wchar_t directory[MAX_PATH]{}, path[MAX_PATH]{};
    const DWORD directory_length = ::GetTempPathW(MAX_PATH, directory);
    Check(directory_length && directory_length < MAX_PATH && ::GetTempFileNameW(directory, L"WAN", 0, path), "Temp capture file");
    struct Remove { const wchar_t* path; ~Remove() { ::DeleteFileW(path); } } remove{path};
    const auto exported = session.Call(L"winand/exportSession", {{L"path", Text(path)}});
    const auto saved = winand::JsonDeserializer::Load(path);
    Check(String(exported, {L"sessionId"}) == String(saved, {L"sessionId"}) && String(saved, {L"sessionId"}) == String(capture, {L"sessionId"}) &&
        Number(saved, {L"protocolVersion"}) == 1 && Number(saved, {L"exitCode"}) == *exit &&
        Field(saved, {L"events"}).serialize(0) == Field(capture, {L"events"}).serialize(0) &&
        Field(saved, {L"firstFailure"}).serialize(0) == failure->serialize(0), "Exported session");
    if (fixture) Check(events.size() == 1 && String(events[0], {L"event"}) == L"fixture.completed", "Fixture event");
    session.Finish();
}

void StopLaunch(const std::filesystem::path& adapter, const std::filesystem::path& program, bool tcp) {
    DapSession session(adapter, tcp); session.Initialize();
    const auto pid = session.Launch(program, true, true);
    session.Stop(L"entry");
    Handle target(::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid)));
    Check(target.value != nullptr, "Open launched process");
    if (tcp) { session.Call(L"terminate"); session.Event(L"terminated"); }
    session.Finish();
    Check(::WaitForSingleObject(target.value, 5000) == WAIT_OBJECT_0, "Owned target terminated");
}

void RestartLaunch(const std::filesystem::path& adapter, const std::filesystem::path& program, bool tcp) {
    DapSession session(adapter, tcp); session.Initialize();
    const auto first = session.Launch(program,true,true); session.Call(L"configurationDone"); session.Stop(L"entry");
    Handle original(::OpenProcess(SYNCHRONIZE,FALSE,static_cast<DWORD>(first)));
    Check(original.value != nullptr,"Open original target");
    const auto restarted = session.Call(L"restart");
    const auto second = Number(restarted,{L"pid"});
    Check(second != first && Number(session.Event(L"process"),{L"body",L"systemProcessId"}) == second,"Restart process event");
    Check(::WaitForSingleObject(original.value,5000) == WAIT_OBJECT_0,"Previous process ended");
    session.Stop(L"entry"); session.Finish();
}

void NativeAttach(const std::filesystem::path& adapter, const std::filesystem::path& program, bool tcp) {
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION child{};
    auto command = L"\"" + program.wstring() + L"\"";
    Check(::CreateProcessW(program.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child) != FALSE,"Start independent fixture");
    Handle target(child.hProcess), main_thread(child.hThread);
    struct Cleanup { HANDLE target; ~Cleanup() { ::TerminateProcess(target,1); ::WaitForSingleObject(target,5000); } } cleanup{target.value};
    DapSession session(adapter,tcp); session.Initialize();
    session.Call(L"attach",{{L"processId",Value{double(child.dwProcessId)}},{L"stopOnEntry",Value{true}}});
    Check(String(session.Event(L"process"),{L"body",L"startMethod"}) == L"attach","Attach process event");
    session.Call(L"configurationDone"); const auto thread = session.Stop(L"entry");
    Check(!session.Stack(thread).empty(),"Attached native stack");
    const auto process = session.Call(L"winand/inspectProcess");
    Check(Number(process, {L"pid"}) == double(child.dwProcessId), "Inspector targets attached process");
    Check(Number(process, {L"monotonicMs"}) >= 0, "Inspector monotonic timestamp");
    (void)session.Call(L"winand/inspectWindows");
    Check(!Boolean(session.Call(L"winand/inspectVfs"), {L"available"}), "Uninstrumented process has no VFS snapshot");
    const auto profile = session.Call(L"winand/profileStart", {{L"intervalMs", Value{100.0}}});
    Check(Number(profile, {L"totalSamples"}) >= 1, "Initial profile sample");
    Check(!Boolean(session.Call(L"winand/profileStop"), {L"active"}), "Profiler stops");
    session.Finish();
    Check(::WaitForSingleObject(target.value,0) == WAIT_TIMEOUT,"Detach does not terminate external process");
}

void SourceStepping(const std::filesystem::path& adapter, const std::filesystem::path& program, const std::filesystem::path& source, bool tcp) {
    DapSession session(adapter, tcp); session.Initialize();
    session.Launch(program, true, false);
    session.Call(L"setExceptionBreakpoints", {{L"filters", Value{Array{Text(L"uncaught")}}}});
    session.Call(L"setBreakpoints", Breakpoint(source, SourceLine(source, "x = inner(x)")));
    session.Call(L"configurationDone");
    auto thread = session.Stop(L"breakpoint");
    const auto outer = session.Stack(thread).at(0);
    Check(Number(session.Stack(thread).at(0),{L"id"}) == Number(outer,{L"id"}),"Stable native frame identity within a stop");
    Check(String(outer, {L"name"}).find(L"outer") != std::wstring::npos, "Outer source frame");
    Check(std::filesystem::equivalent(std::filesystem::path(String(outer,{L"source",L"path"})),source),"Stack frame uses actual source file");
    Check(Number(outer,{L"line"}) == SourceLine(source,"x = inner(x)"),"Stack frame uses actual source line");
    const auto scopes = Items(session.Call(L"scopes", {{L"frameId", Field(outer, {L"id"})}}), {L"scopes"});
    const auto locals = std::find_if(scopes.begin(), scopes.end(), [](const auto& scope) { return scope.string({L"name"}) == L"Locals"; });
    Check(locals != scopes.end(), "Native locals scope");
    const auto variables = Items(session.Call(L"variables", {{L"variablesReference", Field(*locals, {L"variablesReference"})}}), {L"variables"});
    if (!std::any_of(variables.begin(), variables.end(), [](const auto& v) { return v.string({L"name"}) == L"x" && v.string({L"value"}) == L"1"; })) {
        std::cerr << winand::encode_text(Value{variables}.serialize(2), winand::Encoding::Utf8) << "\n";
        throw std::runtime_error("Native local x must equal 1 at the selected source line");
    }
    Check(std::count_if(variables.begin(), variables.end(), [](const auto& v) { return v.string({L"name"}) == L"x"; }) == 1,
        "Exactly one visible x across symbol providers");
    Check(String(session.Call(L"evaluate", {{L"frameId", Field(outer, {L"id"})}, {L"expression", Text(L"x")}, {L"context", Text(L"hover")}}), {L"result"}) == L"1", "Hover uses the same native local");
    Check(String(session.Call(L"evaluate", {{L"expression", Text(L" x ")}, {L"context", Text(L"hover")}}), {L"result"}) == L"1", "Hover without frame uses stopped top frame");
    session.Call(L"setBreakpoints", Breakpoint(source));
    for (const auto& [command, function] : {std::pair{L"stepIn", L"inner"}, {L"stepOut", L"outer"}, {L"next", L"outer"}}) {
        session.Call(command, {{L"threadId", Value{thread}}, {L"granularity", Text(L"line")}});
        thread = session.Stop(L"step");
        const auto frame = session.Stack(thread).at(0);
        Check(String(frame, {L"name"}).find(function) != std::wstring::npos && Number(frame, {L"line"}) > 0, "Source step frame");
        for (const auto& item : session.Stack(thread)) if (const auto path = item.string({L"source",L"path"}))
            Check(std::filesystem::is_regular_file(std::filesystem::path(*path)),"No nonexistent build-machine source paths");
    }
    session.Call(L"continue", Thread(thread)); session.Event(L"terminated"); session.Finish();
}

// A valid PE/PDB pair must not verify a breakpoint against an edited source copy.
void SourceChecksum(const std::filesystem::path& adapter, const std::filesystem::path& program,
                    const std::filesystem::path& source, bool tcp) {
    wchar_t directory[MAX_PATH]{}, filename[MAX_PATH]{};
    const auto length = ::GetTempPathW(MAX_PATH, directory);
    Check(length && length < MAX_PATH && ::GetTempFileNameW(directory, L"WSC", 0, filename), "Temporary source file");
    const std::filesystem::path mapped(filename);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove(path, ec); } } cleanup{mapped};
    std::filesystem::copy_file(source, mapped, std::filesystem::copy_options::overwrite_existing);
    {
        std::ofstream edited(mapped, std::ios::binary | std::ios::app);
        Check(static_cast<bool>(edited << "\n// intentionally changed after compilation\n"), "Edit mapped source");
    }
    DapSession session(adapter, tcp); session.Initialize();
    const auto launch = session.Call(L"launch", {{L"program", Text(std::filesystem::absolute(program).wstring())},
        {L"noDebug", Value{false}}, {L"stopOnEntry", Value{true}}, {L"mixedDebug", Value{false}},
        {L"sourceFileMap", Value{Object{{std::filesystem::absolute(source).wstring(), Text(mapped.wstring())}}}}});
    Check(Number(session.Event(L"process"), {L"body", L"systemProcessId"}) == Number(launch, {L"pid"}), "Source checksum process");
    session.Call(L"configurationDone"); const auto thread = session.Stop(L"entry");
    const auto line = SourceLine(source, "x = inner(x)");
    const auto set = [&] { return Boolean(Items(session.Call(L"setBreakpoints", Breakpoint(mapped, line)), {L"breakpoints"}).at(0), {L"verified"}); };
    Check(!set(), "Edited source must not verify (requires checksum-capable DbgHelp)");
    std::filesystem::copy_file(source, mapped, std::filesystem::copy_options::overwrite_existing);
    Check(set(), "Original source checksum should verify");
    session.Call(L"continue", Thread(thread)); const auto hit = session.Stop(L"breakpoint");
    const auto frame = session.Stack(hit).at(0);
    Check(Number(frame, {L"line"}) == line && std::filesystem::equivalent(String(frame, {L"source", L"path"}), mapped),
        "Breakpoint address round-trips to mapped source and requested line");
    session.Finish();
}

void NativeInspection(const std::filesystem::path& adapter, const std::filesystem::path& program,
                      const std::filesystem::path& source, bool tcp) {
    DapSession session(adapter,tcp); session.Initialize();
    const auto logline = SourceLine(source,"// logpoint"), stopline = SourceLine(source,"// conditional breakpoint");
    const auto breaks = session.Call(L"setBreakpoints",{{L"source",Value{Object{{L"path",Text(source.wstring())}}}},
        {L"breakpoints",Value{Array{Value{Object{{L"line",Value{double(logline)}},{L"hitCondition",Text(L"%2")},{L"logMessage",Text(L"i={i}")}}},
            Value{Object{{L"line",Value{double(stopline)}},{L"condition",Text(L"i == 2")},{L"hitCondition",Text(L">=3")}}}}}}});
    Check(Items(breaks,{L"breakpoints"}).size() == 2,"Breakpoint policies configured");
    session.Launch(program,true,true); session.Call(L"configurationDone");
    const auto thread = session.Stop(L"entry");
    session.Call(L"continue",Thread(thread));
    const auto hit = session.Stop(L"breakpoint");
    Check(hit == thread,"Native thread identity");
    const auto output = session.Event(L"output");
    if (String(output,{L"body",L"output"}) != L"i=1\n") {
        std::cerr << winand::encode_text(output.serialize(2),winand::Encoding::Utf8) << "\n";
        throw std::runtime_error("Hit-count logpoint did not produce i=1");
    }
    const auto frame = session.Stack(thread).at(0);
    Check(Number(frame,{L"line"}) == stopline,"Conditional source breakpoint");
    const auto scopes = Items(session.Call(L"scopes",{{L"frameId",Field(frame,{L"id"})}}),{L"scopes"});
    const auto local = std::find_if(scopes.begin(),scopes.end(),[](const auto& scope){return scope.string({L"name"}) == L"Locals";});
    Check(local != scopes.end(),"Locals scope");
    const auto reference = Field(*local,{L"variablesReference"});
    const auto values = Items(session.Call(L"variables",{{L"variablesReference",reference}}),{L"variables"});
    const auto find = [](const Array& items,const wchar_t* name) -> const Value& {
        for (const auto& item : items) if (item.string({L"name"}) == name) return item;
        throw std::runtime_error("Native variable missing");
    };
    std::set<std::wstring> local_names;
    for (const auto& item : values) Check(local_names.insert(String(item,{L"name"})).second,"No duplicate local names");
    const auto children = [&](const wchar_t* name) {
        const auto& item = find(values,name);
        if (!Number(item,{L"variablesReference"})) {
            std::cerr << winand::encode_text(item.serialize(2),winand::Encoding::Utf8) << "\n";
            throw std::runtime_error("Native aggregate/pointer did not expose children");
        }
        return Items(session.Call(L"variables",{{L"variablesReference",Field(item,{L"variablesReference"})}}),{L"variables"});
    };
    Check(String(find(children(L"data"),L"first"),{L"value"}) == L"7","Native member expansion");
    Check(String(session.Call(L"evaluate",{{L"frameId",Field(frame,{L"id"})},{L"expression",Text(L"data.first")},{L"context",Text(L"hover")}}),{L"result"}) == L"7","Member hover agrees with locals");
    Check(String(find(children(L"numbers"),L"[1]"),{L"value"}) == L"4","Native array expansion");
    Check(String(children(L"pointer").at(0),{L"value"}) == L"7","Native pointer expansion");
    Check(String(session.Call(L"evaluate",{{L"frameId",Field(frame,{L"id"})},{L"expression",Text(L"i == 2")}}),{L"result"}) == L"true","Native watch expression");
    Check(String(session.Call(L"setVariable",{{L"variablesReference",reference},{L"name",Text(L"x")},{L"value",Text(L"20")}}),{L"value"}) == L"20","Native scalar edit");
    const auto memory = Field(find(values,L"watched"),{L"memoryReference"});
    Check(Number(session.Call(L"writeMemory",{{L"memoryReference",memory},{L"data",Text(L"YwAAAA==")}}),{L"bytesWritten"}) == 4,"Memory write");
    Check(String(session.Call(L"readMemory",{{L"memoryReference",memory},{L"count",Value{4.0}}}),{L"data"}) == L"YwAAAA==","Memory readback");
    const auto modules = Items(session.Call(L"modules"),{L"modules"}); Check(!modules.empty(),"Loaded native modules");
    Check(!Items(session.Call(L"loadedSources"),{L"sources"}).empty(),"PDB source enumeration");
    const auto info = session.Call(L"dataBreakpointInfo",{{L"variablesReference",reference},{L"name",Text(L"watched")}});
    const auto installed = session.Call(L"setDataBreakpoints",{{L"breakpoints",Value{Array{Value{Object{{L"dataId",Field(info,{L"dataId"})},{L"accessType",Text(L"write")}}}}}}});
    Check(Boolean(Items(installed,{L"breakpoints"}).at(0),{L"verified"}),"Hardware data breakpoint");
    session.Call(L"setBreakpoints",Breakpoint(source)); session.Call(L"continue",Thread(thread));
    Check(session.Stop(L"data breakpoint") == thread,"Data breakpoint stop");
    session.Call(L"setDataBreakpoints",{{L"breakpoints",Value{Array{}}}});
    const auto functions = session.Call(L"setFunctionBreakpoints",{{L"breakpoints",Value{Array{Value{Object{{L"name",Text(L"Work")}}}}}}});
    Check(Boolean(Items(functions,{L"breakpoints"}).at(0),{L"verified"}),"Native function breakpoint");
    session.Call(L"continue",Thread(thread)); session.Call(L"pause",Thread(thread));
    Check(session.Stop(L"pause") == thread,"Native asynchronous pause");
    session.Call(L"continue",Thread(thread));
    Check(session.Stop(L"breakpoint") == thread && String(session.Stack(thread).at(0),{L"name"}).find(L"Work") != std::wstring::npos,"Function breakpoint hit");
    session.Call(L"continue",Thread(thread)); session.Event(L"terminated"); session.Finish();
}

void UnhandledException(const std::filesystem::path& adapter, const std::filesystem::path& program, bool tcp) {
    DapSession session(adapter, tcp); session.Initialize();
    session.Launch(program, true, false);
    session.Call(L"setExceptionBreakpoints", {{L"filters", Value{Array{Text(L"uncaught")}}}});
    session.Call(L"configurationDone");
    const auto thread = session.Stop(L"exception");
    const auto info = session.Call(L"exceptionInfo", Thread(thread));
    Check(String(info, {L"breakMode"}) == L"unhandled" && String(info, {L"exceptionId"}) == L"0xe0421002", "Only unhandled SEH should stop");
    session.Call(L"continue", Thread(thread)); session.Event(L"terminated"); session.Finish();
}


// Exercise the public WinAnd endpoint, not a directly started LLDB adapter.
void LldbBroker(const std::filesystem::path& adapter, const std::filesystem::path& worker,
                bool tcp, bool worker_omits_initialized = false) {
    DapSession session(adapter,tcp,15s,worker);
    session.EnableReverseFixture();
    session.Initialize(worker_omits_initialized);
    session.Call(L"launch", {{L"program",Text(worker.wstring())}, {L"mixedDebug",Value{false}},
        {L"sourceFileMap",Value{Object{{L"F:/build",Text(L"C:/source")},{L"F:/build/project",Text(L"C:/source/project")}}}},
        {L"env",Value{Object{{L"winand_art_jdwp_connect",Text(L"stale")},{L"OTHER",Text(L"yes")}}}}});
    Check(session.ReverseId() > 0 && session.ReverseId() != 77, "Broker must own outgoing DAP sequence numbers");
    const auto pid = Number(session.Event(L"process"),{L"body",L"systemProcessId"});
    session.Stop(L"entry");
    const auto info = session.Call(L"winand/backendInfo");
    Check(String(info,{L"nativeBackend"}) == L"lldb" && Number(info,{L"pid"}) == pid && !Boolean(info,{L"managedDebugging"}),"Broker backend identity");
    Check(String(Items(session.Call(L"threads"),{L"threads"}).at(0),{L"name"}) == L"LLDB fixture thread","Native request forwarded");
    session.Call(L"winand/inspectProcess");
    const auto profile = session.Call(L"winand/profileStart",{{L"intervalMs",Value{100.0}}});
    Check(Boolean(profile,{L"active"}) && Number(profile,{L"pid"}) == pid,"WinAnd profile in LLDB session");
    session.Call(L"winand/profileStop");
    session.Finish();
}

void LldbNative(const std::filesystem::path& adapter, const std::filesystem::path& worker,
                const std::filesystem::path& program, const std::filesystem::path& source) {
    Check(std::filesystem::is_regular_file(worker), "Bundled LLDB is missing");
    DapSession session(adapter,false,30s);
    session.Call(L"initialize",{{L"adapterID",Text(L"winand")},{L"linesStartAt1",Value{true}},
        {L"columnsStartAt1",Value{true}},{L"pathFormat",Text(L"path")}});
    session.Call(L"launch",{{L"program",Text(program.wstring())},{L"stopOnEntry",Value{false}},{L"mixedDebug",Value{false}}});
    session.Event(L"initialized");
    const auto line = SourceLine(source,"x = inner(x)");
    const auto breaks = session.Call(L"setBreakpoints",Breakpoint(source,line));
    Check(Boolean(Items(breaks,{L"breakpoints"}).at(0),{L"verified"}),"LLDB source breakpoint verified");
    session.Call(L"configurationDone");
    const auto thread = session.Stop(L"breakpoint");
    const auto frame = session.Stack(thread).at(0);
    Check(Number(frame,{L"line"}) == line,"LLDB exact PDB source line");
    const auto scopes = Items(session.Call(L"scopes",{{L"frameId",Field(frame,{L"id"})}}),{L"scopes"});
    bool x = false;
    for (const auto& scope : scopes) {
        if (scope.string({L"name"}) != L"Locals") continue;
        const auto values = Items(session.Call(L"variables",{{L"variablesReference",Field(scope,{L"variablesReference"})}}),{L"variables"});
        for (const auto& value : values)
            if (value.string({L"name"}) == L"x" && value.string({L"value"}) == L"1") x = true;
    }
    Check(x,"LLDB reads native local x");
    session.Call(L"winand/inspectProcess");
    session.Finish();
}

void ArtStartup(const std::filesystem::path& adapter, const std::filesystem::path& program, bool tcp) {
    DapSession session(adapter, tcp, 90s);
    session.Call(L"initialize",{{L"adapterID",Text(L"winand")},{L"linesStartAt1",Value{true}},
        {L"columnsStartAt1",Value{true}},{L"pathFormat",Text(L"path")}});
    session.Event(L"initialized");
    // Breezy's startup probes optional Conscrypt classes with Class.forName;
    // keep this VM/JDWP connectivity test focused on VMStart rather than
    // stopping on that expected class-loader probe.
    session.Call(L"setExceptionBreakpoints", {{L"filters", Value{Array{}}}});
    session.Call(L"launch",{{L"program",Text(program.wstring())},{L"stopOnEntry",Value{true}}});
    session.Call(L"configurationDone");
    const auto native = session.Stop(L"entry", true, true);
    session.Call(L"continue", Thread(native));
    const auto java = session.Stop(L"entry", true);
    Check(java != native, "Expected Java VMStart after LLDB native entry");
    const auto sizes = session.Call(L"winand/jdwpIdSizes");
    for (const auto* key : {L"field", L"method", L"object", L"referenceType", L"frame"}) {
        const auto size = Number(sizes,{key}); Check(size >= 1 && size <= 8,"ART JDWP ID size");
    }
    const auto threads = Items(session.Call(L"threads"),{L"threads"});
    Check(std::any_of(threads.begin(),threads.end(),[&](const auto& item) { return item.number({L"id"}) == java && item.string({L"name"}).value_or(L"").starts_with(L"Java: "); }),"Managed thread in same DAP endpoint");
    const auto raw_threads = Items(session.Call(L"winand/javaThreads"), {L"threads"});
    Check(!raw_threads.empty(), "LLDB backend exposes raw ART Java threads");
    const auto main_thread = std::find_if(raw_threads.begin(), raw_threads.end(),
        [](const auto& item) { return item.string({L"name"}) == L"main"; });
    Check(main_thread != raw_threads.end(), "ART main thread is available through JDWP");
    (void)Items(session.Call(L"winand/javaStack",
        {{L"threadId", Text(String(*main_thread, {L"id"}))}}), {L"frames"});
    session.Call(L"stackTrace",Thread(java)); session.Call(L"continue",Thread(java)); session.Finish();
}

HWND WaitForProcessWindow(DWORD process);

void WaitForRuntimeEvent(const std::filesystem::path& adapter,
                         const std::filesystem::path& program,
                         std::wstring_view expected, bool tcp) {
    const bool aot = expected == L"app.frame.rendered.aot";
    const bool jit_execution = expected == L"app.jit.method.executed";
    Check(expected == L"app.frame.rendered" || aot || jit_execution,
        "--wait-event supports app.frame.rendered, app.frame.rendered.aot and app.jit.method.executed");

    struct EnvironmentValue {
        std::wstring name;
        std::wstring previous;
        bool existed;
        ~EnvironmentValue() {
            if (!name.empty())
                ::SetEnvironmentVariableW(name.c_str(), existed ? previous.c_str() : nullptr);
        }
    };
    struct TemporaryDirectory {
        std::filesystem::path path;
        bool remove_on_destroy = true;
        ~TemporaryDirectory() {
            if (!remove_on_destroy) return;
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    };
    TemporaryDirectory aot_test_root;
    EnvironmentValue app_config_environment;
    EnvironmentValue data_root_environment;
    if (aot || jit_execution) {
        const DWORD root_length = aot
            ? ::GetEnvironmentVariableW(L"WINAND_ART_TEST_ROOT", nullptr, 0) : 0;
        if (root_length) {
            std::wstring root(root_length, L'\0');
            const DWORD copied = ::GetEnvironmentVariableW(L"WINAND_ART_TEST_ROOT",
                root.data(), root_length);
            Check(copied > 0 && copied < root_length, "Read persistent ART test root");
            root.resize(copied);
            aot_test_root.path = std::filesystem::absolute(root);
            aot_test_root.remove_on_destroy = false;
        } else {
            aot_test_root.path = std::filesystem::temp_directory_path() /
                (L"winand-art-aot-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                 std::to_wstring(::GetTickCount64()));
        }
        std::filesystem::create_directories(aot_test_root.path);
        const auto data_root = aot_test_root.path / L"data";
        std::filesystem::create_directories(data_root);
        const DWORD previous_data_length = ::GetEnvironmentVariableW(L"WINAND_DATA", nullptr, 0);
        std::wstring previous_data(previous_data_length, L'\0');
        if (previous_data_length) {
            const DWORD copied = ::GetEnvironmentVariableW(L"WINAND_DATA",
                previous_data.data(), previous_data_length);
            Check(copied > 0 && copied < previous_data_length, "Read prior WINAND_DATA");
            previous_data.resize(copied);
        }
        data_root_environment = {L"WINAND_DATA", std::move(previous_data), previous_data_length != 0};
        Check(::SetEnvironmentVariableW(L"WINAND_DATA", data_root.c_str()) != FALSE,
            "Set isolated AOT WINAND_DATA");
        const auto config = aot_test_root.path / L"app.config";
        std::ofstream file(config, std::ios::binary | std::ios::trunc);
        if (jit_execution) {
            file << "{\"runtime\":{\"optimization\":{\"jit\":true,\"jit_threshold\":0}},"
                    "\"graphics\":{\"renderer\":\"software\"}}";
        } else {
            const auto cache = aot_test_root.path / L"cache";
            const auto cache_json = winand::encode_text(cache.generic_wstring(), winand::Encoding::Utf8);
            file << "{\"runtime\":{\"optimization\":{\"aot\":true,\"jit\":true,\"mode\":\"aot\",\"cache_directory\":\""
                 << cache_json << "\"}},\"graphics\":{\"renderer\":\"software\"}}";
        }
        Check(static_cast<bool>(file), "Write temporary ART optimization app config");
        const DWORD previous_length = ::GetEnvironmentVariableW(L"WINAND_APP_CONFIG", nullptr, 0);
        std::wstring previous(previous_length, L'\0');
        if (previous_length) {
            const DWORD copied = ::GetEnvironmentVariableW(L"WINAND_APP_CONFIG",
                previous.data(), previous_length);
            Check(copied > 0 && copied < previous_length, "Read prior WINAND_APP_CONFIG");
            previous.resize(copied);
        }
        app_config_environment = {L"WINAND_APP_CONFIG", std::move(previous), previous_length != 0};
        Check(::SetEnvironmentVariableW(L"WINAND_APP_CONFIG", config.c_str()) != FALSE,
            "Set AOT app config for packaged runtime");
    }

    const auto run_to_first_frame = [&](std::wstring_view required_cache_event,
                                        bool expect_compiled_app_oat) {
        DapSession session(adapter, tcp, 15s);
        session.Initialize();
        wchar_t debug_attach_value[2]{};
        const bool attach_debugger = ::GetEnvironmentVariableW(L"WINAND_ART_TEST_DEBUG_ATTACH",
            debug_attach_value, static_cast<DWORD>(std::size(debug_attach_value))) == 1 &&
            debug_attach_value[0] == L'1';
        const auto launch_started = std::chrono::steady_clock::now();
        Object launch_arguments{{L"program", Text(std::filesystem::absolute(program).wstring())},
            {L"noDebug", Value{!attach_debugger}}, {L"stopOnEntry", Value{false}},
            {L"mixedDebug", Value{attach_debugger}}};
        Object launch_environment;
        wchar_t verbose_oat[2]{};
        if (::GetEnvironmentVariableW(L"WINAND_ART_VERBOSE_OAT", verbose_oat,
                static_cast<DWORD>(std::size(verbose_oat))) == 1 && verbose_oat[0] == L'1')
            launch_environment.emplace(L"WINAND_ART_VERBOSE_OAT", Text(L"1"));
        wchar_t verbose_jit[2]{};
        if (::GetEnvironmentVariableW(L"WINAND_ART_VERBOSE_JIT", verbose_jit,
                static_cast<DWORD>(std::size(verbose_jit))) == 1 && verbose_jit[0] == L'1')
            launch_environment.emplace(L"WINAND_ART_VERBOSE_JIT", Text(L"1"));
        if (!launch_environment.empty())
            launch_arguments.emplace(L"env", Value{std::move(launch_environment)});
        session.Call(L"launch", std::move(launch_arguments));
        const auto launch_response_at = std::chrono::steady_clock::now();
        std::wcerr << L"DAP launch response after " << std::chrono::duration_cast<std::chrono::milliseconds>(
            launch_response_at - launch_started).count() << L" ms\n";
        session.Call(L"configurationDone");
        const auto pid = Number(session.Event(L"process"), {L"body", L"systemProcessId"});
        std::wcerr << L"DAP process event after " << std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - launch_response_at).count() << L" ms\n";
        Handle target(::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid)));
        Check(target.value != nullptr, "Open packaged runtime process");

        auto timeout = 300s;
        wchar_t timeout_value[16]{};
        if (const DWORD length = ::GetEnvironmentVariableW(L"WINAND_ART_TEST_TIMEOUT_SECONDS",
                timeout_value, static_cast<DWORD>(std::size(timeout_value))); length > 0 &&
            length < std::size(timeout_value)) {
            wchar_t* end = nullptr;
            const auto seconds = std::wcstoul(timeout_value, &end, 10);
            Check(end && *end == L'\0' && seconds > 0 && seconds <= 300,
                "WINAND_ART_TEST_TIMEOUT_SECONDS must be between 1 and 300");
            timeout = std::chrono::seconds(seconds);
        }
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::wstring output;
        bool cache_event_seen = false;
        bool oat_event_seen = false;
        bool compiled_app_oat_executed = false;
        bool compiled_app_oat_capability_reported = false;
        bool compiled_app_oat_supported = false;
        bool app_jit_enabled_reported = false;
        bool jit_probe_input_sent = false;
        bool jit_probe_input_dispatched = false;
        bool jit_method_executed = false;
        bool first_frame_seen = false;
        std::optional<std::chrono::steady_clock::time_point> first_frame_at;
        wchar_t startup_profile_value[2]{};
        const bool startup_profile = ::GetEnvironmentVariableW(L"WINAND_PROFILE_STARTUP",
            startup_profile_value, static_cast<DWORD>(std::size(startup_profile_value))) == 1 &&
            startup_profile_value[0] == L'1';
        for (;;) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::string detail = jit_execution
                    ? "Timed out waiting for a JIT-compiled app method and the first Activity frame."
                    : "Timed out waiting for runtime event 'app.frame.rendered'.";
                const auto capture_path = std::filesystem::temp_directory_path() /
                    (L"winand-dap-session-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                     std::to_wstring(::GetTickCount64()) + L".json");
                try {
                    const auto runtime_capture = session.Call(L"winand/diagnostics");
                    const auto& runtime_events = Items(runtime_capture, {L"events"});
                    const auto first_failure = std::find_if(runtime_events.begin(),
                        runtime_events.end(), [](const Value& item) {
                            return String(item, {L"severity"}) == L"error";
                        });
                    Object capture_fields{
                        {L"protocolVersion", Value{1.0}},
                        {L"processId", Value{pid}},
                        {L"events", Field(runtime_capture, {L"events"})},
                        {L"output", Text(output)},
                    };
                    if (first_failure != runtime_events.end())
                        capture_fields.emplace(L"firstFailure", *first_failure);
                    std::ofstream capture_file(capture_path, std::ios::binary | std::ios::trunc);
                    if (!capture_file) throw std::runtime_error("could not create diagnostic capture");
                    const auto serialized_capture = Value{std::move(capture_fields)}.serialize(0);
                    capture_file << winand::encode_text(serialized_capture, winand::Encoding::Utf8);
                    if (!capture_file) throw std::runtime_error("could not write diagnostic capture");
                    detail += "\nSaved WinAnd diagnostic capture: " +
                        winand::encode_text(capture_path.wstring(), winand::Encoding::Utf8);
                } catch (const std::exception& failure) {
                    detail += "\nCould not save WinAnd diagnostic capture: ";
                    detail += failure.what();
                }
                if (attach_debugger || jit_execution) {
                    try {
                        bool java_stack_collected = false;
                        if (attach_debugger) {
                            const auto threads = Items(session.Call(L"winand/javaThreads"),
                                {L"threads"});
                            for (const auto& item : threads) {
                                const auto name = String(item, {L"name"});
                                if (name != L"main") continue;
                                session.Call(L"winand/suspendJava");
                                const auto frames = Items(session.Call(L"winand/javaStack",
                                    {{L"threadId", Text(String(item, {L"id"}))}}), {L"frames"});
                                detail += "\nART Java thread " +
                                    winand::encode_text(name, winand::Encoding::Utf8) + ":";
                                for (size_t index = 0;
                                     index < (std::min)(frames.size(), size_t{64}); ++index) {
                                    detail += "\n  " + winand::encode_text(
                                        String(frames[index], {L"name"}), winand::Encoding::Utf8);
                                }
                                java_stack_collected = true;
                                break;
                            }
                        }
                        double stopped_thread = 0;
                        if (!java_stack_collected) {
                            session.Call(L"pause");
                            Value stop_event;
                            for (;;) {
                                stop_event = session.NextEvent(30s);
                                const auto event_name = String(stop_event, {L"event"});
                                if (event_name == L"stopped") break;
                                if (event_name == L"exited" || event_name == L"terminated")
                                    throw std::runtime_error("Target exited while collecting startup stacks");
                            }
                            stopped_thread = Number(stop_event, {L"body", L"threadId"});
                        }
                        const auto diagnostics = Items(session.Call(L"winand/diagnostics"), {L"events"});
                        detail += "\nWinAnd diagnostics:";
                        for (const auto& diagnostic : diagnostics) {
                            detail += "\n  " + winand::encode_text(
                                String(diagnostic, {L"event"}) + L" [" +
                                String(diagnostic, {L"stage"}) + L"] " +
                                String(diagnostic, {L"message"}), winand::Encoding::Utf8);
                        }
                        if (!java_stack_collected) {
                            const auto threads = Items(session.Call(L"threads"), {L"threads"});
                            for (const auto& item : threads) {
                                const auto thread = Number(item, {L"id"});
                                const auto frames = Items(session.Call(L"stackTrace",
                                    {{L"threadId", Value{thread}}}), {L"stackFrames"});
                                detail += "\nthread " + std::to_string(static_cast<unsigned long long>(thread)) +
                                    (thread == stopped_thread ? " (paused)" : "") +
                                    ": " + winand::encode_text(String(item, {L"name"}),
                                        winand::Encoding::Utf8);
                                for (size_t index = 0; index < (std::min)(frames.size(), size_t{12}); ++index) {
                                    detail += "\n  " + winand::encode_text(String(frames[index], {L"name"}),
                                        winand::Encoding::Utf8) + " @ " +
                                        winand::encode_text(String(frames[index], {L"instructionPointerReference"}),
                                        winand::Encoding::Utf8);
                                }
                            }
                        }
                    } catch (const std::exception& failure) {
                        detail += "\nCould not collect paused native stacks: ";
                        detail += failure.what();
                    }
                }
                throw std::runtime_error(detail + " Output: " +
                    winand::encode_text(output, winand::Encoding::Utf8));
            }
            Value event;
            try {
                event = session.NextEvent(5s);
            } catch (const std::runtime_error& failure) {
                if (std::string_view(failure.what()).starts_with("DAP message timeout")) continue;
                throw;
            }
            const auto name = String(event, {L"event"});
            if (name == L"output") {
                const auto chunk = String(event, {L"body", L"output"});
                const bool jit_method_marker =
                    chunk.find(L"Executed JIT-compiled app method:") != std::wstring::npos;
                const auto input_position = chunk.find(L"Win32 input kind 1 at (");
                const auto dispatched_position = chunk.find(L"value=1 via Android input dispatch");
                const bool input_dispatched_in_chunk = input_position != std::wstring::npos &&
                    dispatched_position != std::wstring::npos;
                jit_probe_input_dispatched = jit_probe_input_dispatched || input_dispatched_in_chunk;
                jit_method_executed = jit_method_executed || jit_method_marker;
                output += chunk;
                compiled_app_oat_executed = compiled_app_oat_executed ||
                    chunk.find(L"Executed compiled app OAT method:") != std::wstring::npos;
                if (chunk.find(L"compiled app methods are enabled.") != std::wstring::npos) {
                    compiled_app_oat_capability_reported = true;
                    compiled_app_oat_supported = true;
                } else if (chunk.find(L"compiled app methods remain disabled.") != std::wstring::npos) {
                    compiled_app_oat_capability_reported = true;
                    compiled_app_oat_supported = false;
                }
                if (chunk.find(L"App OAT cache hit;") != std::wstring::npos)
                    cache_event_seen = required_cache_event == L"app.oat.cache.hit";
                if (chunk.find(L"App OAT cache miss;") != std::wstring::npos &&
                    required_cache_event == L"app.oat.cache.hit")
                    throw std::runtime_error("Expected a verified app OAT cache hit, but this launch reported "
                        "a cache miss. Output: " +
                        winand::encode_text(output, winand::Encoding::Utf8));
                const bool deferred_cache_check_reported =
                    chunk.find(L"Deferred app OAT verification completed in ") != std::wstring::npos;
                if (deferred_cache_check_reported)
                    std::wcerr << chunk;
                if (required_cache_event == L"app.oat.cache.hit" && deferred_cache_check_reported &&
                    chunk.find(L"cache=hit") != std::wstring::npos)
                    cache_event_seen = true;
                if (required_cache_event == L"app.oat.cache.generated" && deferred_cache_check_reported &&
                    chunk.find(L"cache=generated") != std::wstring::npos)
                    cache_event_seen = true;
                if (required_cache_event == L"app.oat.cache.generated" &&
                    chunk.find(L"Deferred app OAT preparation failed") != std::wstring::npos) {
                    throw std::runtime_error("Background app OAT preparation failed after the first frame. "
                        "Output: " + winand::encode_text(output, winand::Encoding::Utf8));
                }
                if (startup_profile && chunk.find(L"APK and native-library source") != std::wstring::npos)
                    std::wcerr << chunk;
                if (startup_profile && chunk.find(L"[WinAnd ART]") != std::wstring::npos) {
                    size_t offset = 0;
                    while (offset < chunk.size()) {
                        const auto end = chunk.find(L'\n', offset);
                        const auto line = std::wstring_view(chunk).substr(offset,
                            end == std::wstring::npos ? chunk.size() - offset : end - offset);
                        if (line.find(L"[WinAnd ART]") != std::wstring_view::npos)
                            std::wcerr << line << L"\n";
                        if (end == std::wstring::npos) break;
                        offset = end + 1;
                    }
                }
                const bool software_frame_chunk = chunk.find(
                    L"Rendered the Android Activity through the software fallback at ") !=
                    std::wstring::npos;
                const bool hwui_frame_chunk = chunk.find(L"HWUI direct frame ") !=
                    std::wstring::npos;
                if (hwui_frame_chunk && chunk.find(L"readbacks=0") == std::wstring::npos)
                    throw std::runtime_error("HWUI direct frame reported a GPU readback. Output: " +
                        winand::encode_text(chunk, winand::Encoding::Utf8));
                const bool frame_chunk = software_frame_chunk || hwui_frame_chunk;
                const bool oat_diagnostic_chunk =
                    chunk.find(L"Validated and installed cached app OAT") != std::wstring::npos ||
                    chunk.find(L"Verified app OAT cache") != std::wstring::npos ||
                    chunk.find(L"Prepared verified app OAT cache") != std::wstring::npos ||
                    chunk.find(L"Loaded verified, translated OAT ELF") != std::wstring::npos;
                if (!required_cache_event.empty() &&
                    (!cache_event_seen || (aot && !app_jit_enabled_reported) ||
                     (expect_compiled_app_oat &&
                     (!oat_event_seen || !compiled_app_oat_executed))) &&
                    (frame_chunk || oat_diagnostic_chunk || deferred_cache_check_reported ||
                     compiled_app_oat_executed)) {
                    const auto diagnostics = Items(session.Call(L"winand/diagnostics"), {L"events"});
                    for (const auto& record : diagnostics) {
                        const auto diagnostic_name = String(record, {L"event"});
                        cache_event_seen = cache_event_seen || diagnostic_name == required_cache_event;
                        oat_event_seen = oat_event_seen || diagnostic_name == L"art.oat.loaded";
                        app_jit_enabled_reported = app_jit_enabled_reported ||
                            diagnostic_name == L"art.jit.enabled";
                    }
                }
                if (frame_chunk && !first_frame_seen) {
                    const auto cache_check_position = chunk.find(
                        L"Deferred app OAT verification completed in ");
                    const auto frame_position = software_frame_chunk
                        ? chunk.find(L"Rendered the Android Activity through the software fallback at ")
                        : chunk.find(L"HWUI direct frame ");
                    if (cache_check_position != std::wstring::npos &&
                        frame_position != std::wstring::npos && cache_check_position < frame_position)
                        throw std::runtime_error("AOT cache verification completed before the first Activity frame");
                    first_frame_at = std::chrono::steady_clock::now();
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                        *first_frame_at - launch_started).count();
                    std::wcerr << L"First Activity frame after launch request: " << elapsed << L" ms\n";
                }
                first_frame_seen = first_frame_seen || frame_chunk;
                if (jit_execution && first_frame_seen && !jit_probe_input_sent) {
                    HWND window = WaitForProcessWindow(static_cast<DWORD>(pid));
                    Check(window != nullptr, "JIT test could not find the Breezy Weather window");
                    RECT client{};
                    Check(::GetClientRect(window, &client) != FALSE,
                        "JIT test could not read the Breezy Weather client area");
                    const int x = (client.right - client.left) / 2;
                    const int y = (client.bottom - client.top) * 48 / 100;
                    const auto point = MAKELPARAM(x, y);
                    Check(::PostMessageW(window, WM_MOUSEMOVE, 0, point) &&
                          ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point) &&
                          ::PostMessageW(window, WM_LBUTTONUP, 0, point),
                        "JIT test could not post the Breezy Weather warm-up click");
                    jit_probe_input_sent = true;
                }
                if (jit_execution && first_frame_seen && jit_probe_input_dispatched &&
                    jit_method_executed) {
                    session.Finish();
                    Check(::WaitForSingleObject(target.value, 10000) == WAIT_OBJECT_0,
                        "Runtime process did not exit after DAP disconnect");
                    return;
                }
                if (output.find(L"Android WindowManager.addView failed while attaching") !=
                    std::wstring::npos) {
                    throw std::runtime_error("Android WindowManager rejected the first window: " +
                        winand::encode_text(output, winand::Encoding::Utf8));
                }
                if (frame_chunk) {
                    const bool expect_compiled_execution =
                        expect_compiled_app_oat && compiled_app_oat_supported;
                    if (aot && !app_jit_enabled_reported)
                        throw std::runtime_error("AOT/JIT launch did not confirm that ART started with app JIT enabled.");
                    if (required_cache_event == L"app.oat.cache.hit" &&
                        !compiled_app_oat_capability_reported)
                        throw std::runtime_error("AOT cache-hit launch did not report whether its ART build "
                            "supports compiled app methods. Output: " +
                            winand::encode_text(output, winand::Encoding::Utf8));
                    if (!required_cache_event.empty() && oat_event_seen != expect_compiled_execution) {
                        const auto mode_error = expect_compiled_execution
                            ? std::string("AOT cache-hit launch rendered before loading app OAT. Output: ")
                            : std::string("Interpreter-mode AOT launch unexpectedly loaded app OAT before its first frame. Output: ");
                        throw std::runtime_error(mode_error +
                            winand::encode_text(output, winand::Encoding::Utf8));
                    }
                    if (expect_compiled_execution && !compiled_app_oat_executed)
                        throw std::runtime_error("AOT cache-hit launch did not execute a compiled app method. Output: " +
                            winand::encode_text(output, winand::Encoding::Utf8));
                    wchar_t profile_enabled[2]{};
                    if (::GetEnvironmentVariableW(L"WINAND_PROFILE_ELF", profile_enabled,
                            static_cast<DWORD>(std::size(profile_enabled))) == 1 &&
                        profile_enabled[0] == L'1') {
                        size_t offset = 0;
                        while (offset < output.size()) {
                            const auto end = output.find(L'\n', offset);
                            const auto line = std::wstring_view(output).substr(offset,
                                end == std::wstring::npos ? output.size() - offset : end - offset);
                            if (line.find(L"[WinAnd ELF]") != std::wstring_view::npos ||
                                line.find(L"[WinAnd ART]") != std::wstring_view::npos)
                                std::wcerr << line << L'\n';
                            if (end == std::wstring::npos) break;
                            offset = end + 1;
                        }
                    }
                    std::wcerr << L"Observed app.frame.rendered for process " << pid << L"\n";
                    if (jit_execution && !jit_method_executed) {
                        const auto diagnostics = Items(session.Call(L"winand/diagnostics"), {L"events"});
                        const bool jit_enabled = std::ranges::any_of(diagnostics,
                            [](const auto& record) {
                                return String(record, {L"event"}) == L"art.jit.enabled";
                            });
                        Check(jit_enabled,
                            "JIT execution gate did not observe the ART JIT-enabled diagnostic");
                        continue;
                    }
                    if (!required_cache_event.empty() && !cache_event_seen)
                        continue;
                }
                if (first_frame_seen && !required_cache_event.empty() && cache_event_seen) {
                    const bool expect_compiled_execution =
                        expect_compiled_app_oat && compiled_app_oat_supported;
                    if (oat_event_seen != expect_compiled_execution ||
                        compiled_app_oat_executed != expect_compiled_execution)
                        throw std::runtime_error("AOT cache and compiled execution observations do not match "
                            "the requested launch mode. Output: " +
                            winand::encode_text(output, winand::Encoding::Utf8));
                    if (first_frame_at) {
                        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - *first_frame_at).count();
                        std::wcerr << L"Background first-launch OAT generation completed " << elapsed
                                   << L" ms after the first frame.\n";
                    }
                    session.Finish();
                    Check(::WaitForSingleObject(target.value, 10000) == WAIT_OBJECT_0,
                        "Runtime process did not exit after DAP disconnect");
                    return;
                }
                if (frame_chunk && (!jit_execution ||
                    (jit_probe_input_dispatched && jit_method_executed))) {
                    session.Finish();
                    Check(::WaitForSingleObject(target.value, 10000) == WAIT_OBJECT_0,
                        "Runtime process did not exit after DAP disconnect");
                    return;
                }
            } else if (name == L"exited" || name == L"terminated") {
                throw std::runtime_error("Packaged process exited before app.frame.rendered. Output: " +
                    winand::encode_text(output, winand::Encoding::Utf8));
            } else if ((aot || attach_debugger || jit_execution) && name == L"stopped") {
                const auto thread = Number(event, {L"body", L"threadId"});
                auto detail = L"Packaged process stopped before app.frame.rendered: " +
                    winand::JsonSerializer::Serialize(event);
                try {
                    const auto stack = session.Call(L"stackTrace", {{L"threadId", Value{thread}}});
                    detail += L"\nstackTrace: " + winand::JsonSerializer::Serialize(stack);
                    const auto frames = Items(stack, {L"stackFrames"});
                    if (!frames.empty()) {
                        const auto& code_frame = frames.size() > 1 &&
                                String(frames.front(), {L"instructionPointerReference"}) == L"0x0"
                            ? frames[1] : frames.front();
                        try {
                            const auto exception = session.Call(L"exceptionInfo",
                                {{L"threadId", Value{thread}}});
                            detail += L"\nexceptionInfo: " +
                                winand::JsonSerializer::Serialize(exception);
                            const auto scopes = Items(session.Call(L"scopes",
                                {{L"frameId", Field(code_frame, {L"id"})}}), {L"scopes"});
                            for (const auto& scope : scopes) {
                                const auto values = Items(session.Call(L"variables",
                                    {{L"variablesReference", Field(scope,
                                        {L"variablesReference"})}}), {L"variables"});
                                detail += L"\n" + String(scope, {L"name"}) + L": " +
                                    winand::JsonSerializer::Serialize(Value{values});
                                for (const auto& group : values) {
                                    if (!Number(group, {L"variablesReference"})) continue;
                                    const auto nested = Items(session.Call(L"variables",
                                        {{L"variablesReference", Field(group,
                                            {L"variablesReference"})}}), {L"variables"});
                                    detail += L"\n" + String(group, {L"name"}) + L": " +
                                        winand::JsonSerializer::Serialize(Value{nested});
                                }
                            }
                        } catch (const std::exception& failure) {
                            detail += L"\nexception/register query failed: " +
                                winand::decode_text(failure.what());
                        }
                        if (const auto address = String(code_frame,
                                {L"instructionPointerReference"}); !address.empty()) {
                            try {
                                detail += L"\ncaller memory: " +
                                    winand::JsonSerializer::Serialize(session.Call(L"readMemory",
                                        {{L"memoryReference", Text(address)},
                                         {L"offset", Value{-16.0}},
                                         {L"count", Value{32.0}}}));
                            } catch (const std::exception& failure) {
                                detail += L"\ncaller memory read failed: " +
                                    winand::decode_text(failure.what());
                            }
                            try {
                                detail += L"\ndisassembly: " + winand::JsonSerializer::Serialize(
                                    session.Call(L"disassemble", {{L"memoryReference", Text(address)},
                                        {L"instructionOffset", Value{-16.0}},
                                        {L"instructionCount", Value{12.0}},
                                        {L"resolveSymbols", Value{true}}}));
                            } catch (const std::exception& failure) {
                                detail += L"\ndisassembly failed: " +
                                    winand::decode_text(failure.what());
                            }
                        }
                    }
                    detail += L"\nmodules: " + winand::JsonSerializer::Serialize(
                        session.Call(L"modules"));
                } catch (const std::exception& failure) {
                    detail += L"\nstackTrace failed: " + winand::decode_text(failure.what());
                }
                throw std::runtime_error(winand::encode_text(detail, winand::Encoding::Utf8) +
                    "\nOutput: " + winand::encode_text(output, winand::Encoding::Utf8));
            }
        }
    };

    if (!aot) {
        run_to_first_frame({}, false);
        return;
    }
    wchar_t cache_hit_only[2]{};
    const bool skip_generation = ::GetEnvironmentVariableW(L"WINAND_ART_TEST_CACHE_HIT_ONLY",
        cache_hit_only, static_cast<DWORD>(std::size(cache_hit_only))) == 1 && cache_hit_only[0] == L'1';
    if (!skip_generation) run_to_first_frame(L"app.oat.cache.generated", false);
    run_to_first_frame(L"app.oat.cache.hit", true);
}

struct WindowSearch {
    DWORD process = 0;
    HWND result = nullptr;
};

BOOL CALLBACK FindProcessWindow(HWND window, LPARAM parameter) {
    auto& search = *reinterpret_cast<WindowSearch*>(parameter);
    DWORD process = 0;
    ::GetWindowThreadProcessId(window, &process);
    RECT client{};
    if (process == search.process && ::IsWindowVisible(window) &&
        ::GetClientRect(window, &client) && client.right >= 900 && client.bottom >= 650)
        search.result = window;
    return search.result ? FALSE : TRUE;
}

HWND WaitForProcessWindow(DWORD process) {
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    while (std::chrono::steady_clock::now() < deadline) {
        WindowSearch search{process};
        ::EnumWindows(FindProcessWindow, reinterpret_cast<LPARAM>(&search));
        if (search.result) return search.result;
        ::Sleep(100);
    }
    return nullptr;
}

void BreezyHwuiResize(const std::filesystem::path& adapter,
                      const std::filesystem::path& program, bool tcp) {
    struct EnvironmentValue {
        std::wstring name;
        std::wstring previous;
        bool existed = false;
        ~EnvironmentValue() {
            if (!name.empty())
                ::SetEnvironmentVariableW(name.c_str(), existed ? previous.c_str() : nullptr);
        }
    };
    struct TemporaryDirectory {
        std::filesystem::path path;
        ~TemporaryDirectory() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    };
    const auto save_environment = [](std::wstring_view name) {
        EnvironmentValue value;
        value.name = name;
        const DWORD length = ::GetEnvironmentVariableW(value.name.c_str(), nullptr, 0);
        value.existed = length != 0;
        if (length) {
            value.previous.resize(length);
            const DWORD copied = ::GetEnvironmentVariableW(value.name.c_str(),
                value.previous.data(), length);
            Check(copied > 0 && copied < length, "Read prior HWUI test environment");
            value.previous.resize(copied);
        }
        return value;
    };
    auto data_environment = save_environment(L"WINAND_DATA");
    auto config_environment = save_environment(L"WINAND_APP_CONFIG");
    TemporaryDirectory temporary{
        std::filesystem::temp_directory_path() /
            (L"winand-hwui-resize-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
             std::to_wstring(::GetTickCount64()))};
    std::filesystem::create_directories(temporary.path / L"data");
    const auto config = temporary.path / L"app.config";
    {
        std::ofstream file(config, std::ios::binary | std::ios::trunc);
        file << "{\"graphics\":{\"renderer\":\"gpu\"}}";
        Check(static_cast<bool>(file), "Write HWUI resize app config");
    }
    Check(::SetEnvironmentVariableW(L"WINAND_DATA",
        (temporary.path / L"data").c_str()) != FALSE, "Set HWUI resize data root");
    Check(::SetEnvironmentVariableW(L"WINAND_APP_CONFIG", config.c_str()) != FALSE,
        "Set HWUI resize app config");

    DapSession session(adapter, tcp, 30s);
    session.Initialize();
    const auto launch_started = std::chrono::steady_clock::now();
    session.Call(L"launch", {{L"program", Text(std::filesystem::absolute(program).wstring())},
        {L"noDebug", Value{true}}, {L"stopOnEntry", Value{false}}});
    session.Call(L"configurationDone");
    const auto pid = static_cast<DWORD>(Number(session.Event(L"process"),
        {L"body", L"systemProcessId"}));
    Handle target(::OpenProcess(SYNCHRONIZE, FALSE, pid));
    Check(target.value != nullptr, "Open HWUI resize process");

    std::wstring output;
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    const auto next_output = [&]() {
        for (;;) {
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("Timed out waiting for direct HWUI frames. Output: " +
                    winand::encode_text(output, winand::Encoding::Utf8));
            Value event;
            try {
                event = session.NextEvent(5s);
            } catch (const std::runtime_error& failure) {
                if (std::string_view(failure.what()).starts_with("DAP message timeout")) continue;
                throw;
            }
            const auto name = String(event, {L"event"});
            if (name == L"output") {
                output += String(event, {L"body", L"output"});
                return;
            }
            if (name == L"exited" || name == L"terminated")
                throw std::runtime_error("Breezy exited during direct HWUI resize: " +
                    winand::encode_text(output, winand::Encoding::Utf8));
        }
    };
    while (output.find(L"HWUI direct frame ") == std::wstring::npos) next_output();
    const auto first_hwui_frame_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - launch_started).count();
    Check(output.find(L"readbacks=0") != std::wstring::npos,
        "The first HWUI frame used a GPU readback");
    HWND window = WaitForProcessWindow(pid);
    Check(window != nullptr, "Breezy host window did not appear after its direct HWUI frame");
    RECT outer{};
    Check(::GetWindowRect(window, &outer) != FALSE, "Read HWUI window bounds");
    const int new_outer_width = outer.right - outer.left - 128;
    const int new_outer_height = outer.bottom - outer.top - 64;
    Check(new_outer_width > 600 && new_outer_height > 500, "HWUI resize target is too small");
    // Require ongoing swaps without further input before starting the resize.
    const auto idle_start = output.size();
    while (output.find(L"HWUI direct frame ", idle_start) == std::wstring::npos) next_output();
    const auto drag_start = output.size();
    for (int step = 1; step < 8; ++step) {
        Check(::SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left - step * 16,
            outer.bottom - outer.top - step * 8, SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER),
            "Resize Breezy during live sizing");
        ::Sleep(16);
    }
    const auto output_start = output.size();
    Check(::SetWindowPos(window, nullptr, 0, 0, new_outer_width, new_outer_height,
        SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER) != FALSE,
        "Resize Breezy host window for direct HWUI frame check");
    RECT client{};
    Check(::GetClientRect(window, &client) != FALSE, "Read resized HWUI client bounds");
    const auto dimensions = std::to_wstring(client.right) + L"x" +
        std::to_wstring(client.bottom);
    const auto direct_frame = L" at " + dimensions + L" readbacks=0";
    const auto host_present = L"Presented resized Activity " + dimensions +
        L" via DirectComposition";
    while (output.find(direct_frame, output_start) == std::wstring::npos ||
           output.find(host_present, output_start) == std::wstring::npos) next_output();
    const auto intermediate = std::wstring_view(output).substr(drag_start);
    unsigned sizes = 0;
    for (int step = 1; step < 8; ++step) {
        const auto size = std::to_wstring(client.right + (8 - step) * 16) + L"x" +
            std::to_wstring(client.bottom + (8 - step) * 8);
        if (intermediate.find(L"Presented resized Activity " + size + L" via DirectComposition") !=
            std::wstring_view::npos || intermediate.find(L"Presented live resize " + size + L" at native scale") !=
            std::wstring_view::npos) ++sizes;
    }
    std::wcerr << L"Presented " << sizes << L" intermediate sizes during the resize burst.\n";
    Check(sizes > 0, "No intermediate sizes presented during live resize");
    const auto grow_start = output.size();
    RECT smaller{};
    Check(::GetWindowRect(window, &smaller), "Read window bounds before live growth");
    for (int step = 1; step <= 8; ++step) {
        RECT proposal = smaller;
        proposal.right += step * 16;
        proposal.bottom += step * 8;
        const RECT requested = proposal;
        Check(::SendMessageW(window, WM_SIZING, WMSZ_BOTTOMRIGHT,
            reinterpret_cast<LPARAM>(&proposal)) && ::EqualRect(&proposal, &requested),
            "The renderer replaced the mouse drag bounds");
        Check(::SetWindowPos(window, nullptr, 0, 0, proposal.right - proposal.left,
            proposal.bottom - proposal.top, SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER),
            "Apply live mouse sizing");
        if (step != 8) ::Sleep(16);
    }
    ::SendMessageW(window, WM_EXITSIZEMOVE, 0, 0);
    const auto restored = std::to_wstring(client.right + 128) + L"x" +
        std::to_wstring(client.bottom + 64);
    while (output.find(L"Presented resized Activity " + restored + L" via DirectComposition",
                       grow_start) == std::wstring::npos ||
           output.find(L" at " + restored + L" readbacks=0", grow_start) == std::wstring::npos)
        next_output();
    const auto release_frame = output.size();
    while (output.find(L"HWUI direct frame ", release_frame) == std::wstring::npos) next_output();
    RECT grown{};
    Check(::GetWindowRect(window, &grown) && ::EqualRect(&outer, &grown),
        "Live drag did not restore the original window bounds");
    std::wcerr << L"First direct HWUI frame after launch request: " << first_hwui_frame_ms
               << L" ms; observed DirectComposition presentation at " << dimensions
               << L" after resizing Breezy Weather.\n";
    wchar_t startup_profile_value[2]{};
    if (::GetEnvironmentVariableW(L"WINAND_PROFILE_STARTUP", startup_profile_value,
            static_cast<DWORD>(std::size(startup_profile_value))) == 1 &&
        startup_profile_value[0] == L'1') {
        size_t offset = 0;
        while (offset < output.size()) {
            const auto end = output.find(L'\n', offset);
            const auto line = std::wstring_view(output).substr(offset,
                end == std::wstring::npos ? output.size() - offset : end - offset);
            if (line.find(L"[WinAnd ART]") != std::wstring_view::npos)
                std::wcerr << line << L'\n';
            if (end == std::wstring::npos) break;
            offset = end + 1;
        }
    }
    session.Finish();
    Check(::WaitForSingleObject(target.value, 10000) == WAIT_OBJECT_0,
        "Breezy did not stop after the HWUI resize test disconnected");
}

struct ClientCapture {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> pixels;
};

ClientCapture CaptureClient(HWND window, const std::filesystem::path& save_to = {}) {
    RECT client{};
    if (!::IsWindow(window) || !::GetClientRect(window, &client)) return {};
    POINT origin{0, 0};
    if (!::ClientToScreen(window, &origin)) return {};
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) return {};
    HDC screen = ::GetDC(nullptr);
    if (!screen) return {};
    HDC memory = ::CreateCompatibleDC(screen);
    HBITMAP bitmap = memory ? ::CreateCompatibleBitmap(screen, width, height) : nullptr;
    if (!memory || !bitmap) {
        if (bitmap) ::DeleteObject(bitmap);
        if (memory) ::DeleteDC(memory);
        ::ReleaseDC(nullptr, screen);
        return {};
    }
    const auto previous = ::SelectObject(memory, bitmap);
    const bool copied = ::BitBlt(memory, 0, 0, width, height, screen,
        origin.x, origin.y, SRCCOPY | CAPTUREBLT) != FALSE;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    ::SelectObject(memory, previous);
    const int lines = copied ? ::GetDIBits(memory, bitmap, 0, height, pixels.data(), &info,
        DIB_RGB_COLORS) : 0;
    ::DeleteObject(bitmap);
    ::DeleteDC(memory);
    ::ReleaseDC(nullptr, screen);
    if (lines != height) return {};
    if (!save_to.empty()) {
        BITMAPFILEHEADER file_header{};
        file_header.bfType = 0x4d42;
        file_header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        file_header.bfSize = file_header.bfOffBits +
            static_cast<DWORD>(pixels.size() * sizeof(std::uint32_t));
        std::ofstream output(save_to, std::ios::binary | std::ios::trunc);
        if (output) {
            output.write(reinterpret_cast<const char*>(&file_header), sizeof(file_header));
            output.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
            output.write(reinterpret_cast<const char*>(pixels.data()),
                static_cast<std::streamsize>(pixels.size() * sizeof(std::uint32_t)));
            if (!output) return {};
        } else return {};
    }
    return {width, height, std::move(pixels)};
}

std::size_t ChangedHoverPixels(const ClientCapture& idle, const ClientCapture& hovered,
                               const ClientCapture& restored, int x, int y) {
    if (!idle.width || idle.width != hovered.width || idle.width != restored.width ||
        idle.height != hovered.height || idle.height != restored.height) return 0;
    std::size_t changed = 0;
    for (int row = (std::max)(0, y - 24); row < (std::min)(idle.height, y + 24); ++row) {
        for (int col = (std::max)(0, x - 80); col < (std::min)(idle.width, x + 80); ++col) {
            const auto i = static_cast<std::size_t>(row) * idle.width + col;
            changed += idle.pixels[i] == restored.pixels[i] && idle.pixels[i] != hovered.pixels[i];
        }
    }
    return changed;
}

[[maybe_unused]] bool IsLightContentCenter(const ClientCapture& capture) {
    if (!capture.width || !capture.height || capture.pixels.empty()) return false;
    const auto center = capture.pixels[static_cast<std::size_t>(capture.height / 2) *
        capture.width + capture.width / 2];
    return (center & 0xff) > 230 && ((center >> 8) & 0xff) > 230 &&
        ((center >> 16) & 0xff) > 230;
}

[[maybe_unused]] ClientCapture WaitForStableCapture(HWND window, std::chrono::seconds timeout = 8s,
                                   bool wait_for_content = false) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    ClientCapture previous;
    unsigned stable_samples = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        ::Sleep(100);
        auto current = CaptureClient(window);
        if (current.pixels.empty()) return {};
        if (current.width == previous.width && current.height == previous.height &&
            current.pixels == previous.pixels) {
            if (++stable_samples >= 3 && (!wait_for_content || IsLightContentCenter(current)))
                return current;
        } else {
            stable_samples = 0;
        }
        previous = std::move(current);
    }
    return previous;
}

void BreezyInteraction(const std::filesystem::path& adapter,
                       const std::filesystem::path& program, bool tcp, bool gpu) {
    const auto data_root = std::filesystem::temp_directory_path() /
        (L"winand-art-interaction-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
         std::to_wstring(::GetTickCount64()));
    const DWORD previous_data_length = ::GetEnvironmentVariableW(L"WINAND_DATA", nullptr, 0);
    std::wstring previous_data(previous_data_length, L'\0');
    if (previous_data_length) {
        const DWORD copied = ::GetEnvironmentVariableW(L"WINAND_DATA",
            previous_data.data(), previous_data_length);
        Check(copied > 0 && copied < previous_data_length, "Read prior WINAND_DATA");
        previous_data.resize(copied);
    }
    const bool had_previous_data = previous_data_length != 0;
    std::filesystem::create_directories(data_root);
    Check(::SetEnvironmentVariableW(L"WINAND_DATA", data_root.c_str()) != FALSE,
        "Set isolated WINAND_DATA");

    DapSession session(adapter, tcp, 30s);
    session.Initialize();
    session.Call(L"launch", {{L"program", Text(std::filesystem::absolute(program).wstring())},
        {L"noDebug", Value{true}}, {L"stopOnEntry", Value{false}}});
    session.Call(L"configurationDone");
    const auto pid = static_cast<DWORD>(Number(session.Event(L"process"),
        {L"body", L"systemProcessId"}));
    Handle target(::OpenProcess(SYNCHRONIZE, FALSE, pid));
    Check(target.value != nullptr, "Open Breezy Weather process");
    ::Sleep(1200);
    WindowSearch startup_window{pid};
    ::EnumWindows(FindProcessWindow, reinterpret_cast<LPARAM>(&startup_window));
    Check(startup_window.result == nullptr,
        "Breezy Weather host window was shown before its first Activity frame");

    std::wstring output;
    const auto startup_deadline = std::chrono::steady_clock::now() + 60s;
    for (;;) {
        if (std::chrono::steady_clock::now() >= startup_deadline) {
            throw std::runtime_error(
                "Timed out waiting for Breezy Weather's first frame. Output: " +
                winand::encode_text(output, winand::Encoding::Utf8));
        }
        Value event;
        try {
            event = session.NextEvent(5s);
        } catch (const std::runtime_error& failure) {
            if (std::string_view(failure.what()).starts_with("DAP message timeout")) continue;
            throw;
        }
        bool first_frame_reported = false;
        if (String(event, {L"event"}) == L"output") {
            output += String(event, {L"body", L"output"});
            if (output.find(L"Android WindowManager.addView failed while attaching") !=
                std::wstring::npos) {
                throw std::runtime_error("Android WindowManager rejected the first window: " +
                    winand::encode_text(output, winand::Encoding::Utf8));
            }
            first_frame_reported = output.find(gpu ? L"HWUI direct frame " :
                L"Rendered the Android Activity through the software fallback at ") !=
                std::wstring::npos;
        } else if (String(event, {L"event"}) == L"exited" ||
                   String(event, {L"event"}) == L"terminated") {
            throw std::runtime_error("Breezy Weather exited before its first frame: " +
                winand::encode_text(output, winand::Encoding::Utf8));
        }
        if (first_frame_reported) break;
    }

    HWND window = WaitForProcessWindow(pid);
    Check(window != nullptr,
        "Breezy Weather host window was not shown after its first Activity frame");
    if (!::IsWindow(window)) {
        DWORD exit_code = 0;
        ::GetExitCodeProcess(target.value, &exit_code);
        throw std::runtime_error("Breezy Weather host HWND closed before capture (pid " +
            std::to_string(pid) + ", exit " + std::to_string(exit_code) + "). Output: " +
            winand::encode_text(output, winand::Encoding::Utf8));
    }
    // Limit metrics to one frame. GPU mode checks swap serials without reading pixels.
    const auto frame_metric = [&](int generation, std::wstring_view metric)
        -> std::optional<std::uint64_t> {
        const auto prefix = (gpu ? L"readbacks=0; Activity generation " :
            L"Produced a software frame for Activity generation ") +
            std::to_wstring(generation) + L";";
        const auto frame = output.find(prefix);
        if (frame == std::wstring::npos) return std::nullopt;
        const auto start = output.rfind(L'\n', frame) + 1;
        const auto line = std::wstring_view(output).substr(start, output.find(L'\n', frame) - start);
        const auto pos = line.find(metric);
        if (pos == std::wstring_view::npos) return std::nullopt;
        return std::stoull(std::wstring(line.substr(pos + metric.size())));
    };
    const auto frame_id = [&](int generation) {
        return frame_metric(generation, gpu ? L"HWUI direct frame " : L"fingerprint=");
    };
    const auto initial_id = frame_id(1);
    Check(initial_id.has_value(), "Missing initial frame for the requested renderer");
    const auto initial_do_frame_count = frame_metric(1, L"doFrameCount=");
    Check(initial_do_frame_count.has_value(),
        "Breezy Weather's initial Activity frame did not report Choreographer progress");
    const auto initial_frame_time = frame_metric(1, L"frameTimeNanos=");
    Check(initial_frame_time.has_value(),
        "Breezy Weather's initial Activity frame did not report its Choreographer timestamp");
    RECT client{};
    Check(::GetClientRect(window, &client) != FALSE, "Read Breezy Weather client area");
    const int x = (client.right - client.left) / 2;
    const int clicked_y = (client.bottom - client.top) * 48 / 100;
    const bool posted = ::GetEnvironmentVariableW(L"WINAND_ART_TEST_POST_CLICK", nullptr, 0) != 0;
    if (!posted) {
        ::BringWindowToTop(window);
        (void)::SetForegroundWindow(window);
        const auto activation_deadline = std::chrono::steady_clock::now() + 2s;
        while (::GetForegroundWindow() != window &&
               std::chrono::steady_clock::now() < activation_deadline)
            ::Sleep(10);
        Check(::GetForegroundWindow() == window,
            "Activate Breezy Weather before sending real mouse input");
    }
    // Drive the window procedure deterministically. A real cursor outside
    // the window can cause TrackMouseEvent to send a leave immediately.
    POINT hover_position{x, clicked_y};
    Check(::ClientToScreen(window, &hover_position), "Resolve hover position");
    if (!posted) {
        POINT away{20, 20};
        Check(::ClientToScreen(window, &away) && ::SetCursorPos(away.x, away.y),
              "Move away from the location button");
        const auto idle = WaitForStableCapture(window, 2s);
        Check(::SetCursorPos(hover_position.x, hover_position.y), "Position hover cursor");
        const auto hovered = WaitForStableCapture(window, 2s);
        Check(::SetCursorPos(away.x, away.y), "Leave the location button");
        const auto restored = WaitForStableCapture(window, 2s);
        std::wcerr << L"Button pixels changed and restored on hover: "
                   << ChangedHoverPixels(idle, hovered, restored, x, clicked_y)
                   << L" in " << idle.width << L"x" << idle.height << L"\n";
    }
    Check(::PostMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(x, clicked_y)) &&
          ::PostMessageW(window, WM_MOUSELEAVE, 0, 0), "Post mouse hover and leave");
    if (posted) {
        // Exercise the same window procedure on a desktop without foreground rights.
        const auto point = MAKELPARAM(x, clicked_y);
        Check(::PostMessageW(window, WM_MOUSEMOVE, 0, point) &&
              ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point) &&
              ::PostMessageW(window, WM_LBUTTONUP, 0, point),
            "Post Breezy Weather button messages");
    } else {
        Check(::SetCursorPos(hover_position.x, hover_position.y) &&
              ::GetForegroundWindow() == window && ::WindowFromPoint(hover_position) == window,
              "Confirm Breezy Weather owns the click target");
        INPUT click[2]{};
        click[0].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].type = INPUT_MOUSE;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        Check(::SendInput(static_cast<UINT>(std::size(click)), click, sizeof(click[0])) ==
                  static_cast<UINT>(std::size(click)),
            "Send Breezy Weather mouse down/up through Win32 input");
    }
    ::Sleep(500);
    const auto interaction_deadline = std::chrono::steady_clock::now() + 15s;
    bool button_down_dispatched = false;
    bool search_activity_launched = false;
    bool search_activity_frame_produced = false;
    bool later_choreographer_frame_seen = false;
    const auto later_choreographer_sequence =
        L"Choreographer completed doFrame sequence " +
        std::to_wstring(*initial_do_frame_count + 1);
    while ((!button_down_dispatched || !search_activity_launched ||
            !search_activity_frame_produced || !later_choreographer_frame_seen) &&
           std::chrono::steady_clock::now() < interaction_deadline) {
        Value event;
        try {
            event = session.NextEvent(2s);
        } catch (const std::runtime_error& failure) {
            if (std::string_view(failure.what()).starts_with("DAP message timeout")) continue;
            throw;
        }
        if (String(event, {L"event"}) == L"output") {
            output += String(event, {L"body", L"output"});
            const bool input_event_seen =
                output.find(L"Win32 input kind 1 at (") != std::wstring::npos;
            const bool input_was_dispatched =
                output.find(L"value=1 via ViewRootImpl.processRawInputEvent") != std::wstring::npos ||
                output.find(L"value=1 via Android input dispatch") != std::wstring::npos;
            button_down_dispatched = input_event_seen && input_was_dispatched;
            search_activity_launched = output.find(
                L"Activity launched: org.breezyweather.ui.search.SearchActivity") != std::wstring::npos;
            search_activity_frame_produced = frame_id(2).has_value();
            later_choreographer_frame_seen = output.find(later_choreographer_sequence) !=
                std::wstring::npos;
        } else if (String(event, {L"event"}) == L"exited" ||
                   String(event, {L"event"}) == L"terminated") {
            break;
        }
    }

    if (search_activity_frame_produced) {
        RECT outer{};
        Check(::GetWindowRect(window, &outer) && ::GetClientRect(window, &client),
              "Read search window bounds");
        for (const int delta : {-128, 0}) {
            const int width = outer.right - outer.left + delta;
            const int height = outer.bottom - outer.top + delta / 2;
            Check(::SetWindowPos(window, nullptr, 0, 0, width, height,
                  SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER) != FALSE, "Resize search window");
            const auto marker = L"Presented resized Activity " +
                std::to_wstring(client.right + delta) + L"x" +
                std::to_wstring(client.bottom + delta / 2) + (gpu ? L" via DirectComposition" : L" via ");
            const auto start = output.size();
            const auto deadline = std::chrono::steady_clock::now() + 10s;
            while (output.find(marker, start) == std::wstring::npos &&
                   std::chrono::steady_clock::now() < deadline) {
                try {
                    const auto event = session.NextEvent(1s);
                    if (String(event, {L"event"}) == L"output")
                        output += String(event, {L"body", L"output"});
                } catch (const std::runtime_error& failure) {
                    if (!std::string_view(failure.what()).starts_with("DAP message timeout")) throw;
                }
            }
            Check(output.find(marker, start) != std::wstring::npos,
                ("Missing " + winand::encode_text(marker, winand::Encoding::Utf8)).c_str());
        }
    }
    const auto search_id = frame_id(2);
    const auto search_do_frame_count = frame_metric(2, L"doFrameCount=");
    session.Finish();
    Check(::WaitForSingleObject(target.value, 10000) == WAIT_OBJECT_0,
        "Breezy Weather did not stop after DAP disconnect");
    ::SetEnvironmentVariableW(L"WINAND_DATA",
        had_previous_data ? previous_data.c_str() : nullptr);
    std::filesystem::remove_all(data_root);
    {
        std::wofstream transcript(std::filesystem::temp_directory_path() /
            L"winand-breezy-interaction-output.txt", std::ios::trunc);
        transcript << output;
    }
    Check(button_down_dispatched && search_activity_launched && search_id.has_value() &&
          search_do_frame_count.has_value(), ("Breezy Weather did not report the Android button dispatch, location-search Activity launch, and new Activity frame production. Output: " +
        winand::encode_text(output, winand::Encoding::Utf8)).c_str());
    for (const int action : {9, 7, 10})
        Check(output.find(L"Dispatched mouse hover action=" + std::to_wstring(action) + L".") !=
              std::wstring::npos, "Missing Android hover enter, move or exit");
    if (gpu)
        Check(output.find(L"Produced a software frame") == std::wstring::npos &&
              *search_id > *initial_id, "HWUI lost direct rendering during interaction");
    Check(*initial_id != *search_id,
        "Location search Activity frame identifier did not change from the launcher frame");
    Check(later_choreographer_frame_seen,
        "Choreographer did not complete a newer doFrame after the Breezy input transition");
    const auto next_sequence_at = output.find(later_choreographer_sequence);
    const auto next_time_at = output.find(L" at frameTimeNanos=", next_sequence_at);
    Check(next_time_at != std::wstring::npos,
        "The post-input Choreographer frame did not report its vsync timestamp");
    const auto next_time_begin = next_time_at + std::wstring_view(L" at frameTimeNanos=").size();
    const auto next_time_end = output.find_first_not_of(L"0123456789", next_time_begin);
    const auto next_frame_time = std::stoull(output.substr(next_time_begin,
        (next_time_end == std::wstring::npos ? output.size() : next_time_end) - next_time_begin));
    Check(next_frame_time > *initial_frame_time,
        "Choreographer's post-input frame timestamp did not advance");
    std::wcerr << L"Observed Breezy Weather click at client (" << x << L"," << clicked_y
               << L") in " << client.right - client.left << L"x" << client.bottom - client.top
               << L", Android dispatch, SearchActivity launch, and a new frame.\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        Check(argc >= 3, "Usage: dap_session_tests adapter program [--native|--stop|--source-step|--inspection|--exception|--jdwp|--art|--wait-event name|--breezy-interaction|--breezy-hwui-interaction|--breezy-hwui-resize] [--tcp] [--source path] [expected-event]");
        Winsock winsock;
        const auto adapter = std::filesystem::absolute(argv[1]);
        const auto program = std::filesystem::absolute(argv[2]);
        auto source = std::filesystem::path(__FILE__).parent_path() / L"diagnostic_fixture.cpp";
        bool tcp = false; std::wstring mode, expected;
        std::filesystem::path worker;
        for (int i = 3; i < argc; ++i) {
            const std::wstring_view arg(argv[i]);
            if (arg == L"--tcp") tcp = true;
            else if (arg == L"--worker") { Check(i + 1 < argc, "Missing --worker value"); worker = std::filesystem::absolute(argv[++i]); }
            else if (arg == L"--source") { Check(i + 1 < argc, "Missing --source value"); source = argv[++i]; }
            else if (arg == L"--wait-event") { Check(i + 1 < argc, "Missing --wait-event value"); mode = arg; expected = argv[++i]; }
            else if (arg.starts_with(L"--")) { Check(mode.empty(), "Multiple test modes"); mode = arg; }
            else if (expected.empty()) expected = arg;
            else Check(false, "Unexpected extra argument");
        }
        if (mode == L"--lldb-broker") LldbBroker(adapter,program,tcp);
        else if (mode == L"--lldb-broker-no-initialized") LldbBroker(adapter,program,tcp,true);
        else if (mode == L"--lldb-native") { Check(!worker.empty(),"Missing LLDB worker"); LldbNative(adapter,worker,program,source); }
        else if (mode == L"--jdwp") JavaProtocol(adapter, tcp);
        else if (mode == L"--mixed-art") ArtStartup(adapter, program, tcp);
        else if (mode == L"--stop") StopLaunch(adapter, program, tcp);
        else if (mode == L"--restart") RestartLaunch(adapter,program,tcp);
        else if (mode == L"--attach") NativeAttach(adapter,program,tcp);
        else if (mode == L"--source-step") SourceStepping(adapter, program, source, tcp);
        else if (mode == L"--source-checksum") SourceChecksum(adapter, program, source, tcp);
        else if (mode == L"--inspection") NativeInspection(adapter, program, source, tcp);
        else if (mode == L"--exception") UnhandledException(adapter, program, tcp);
        else if (mode == L"--wait-event") WaitForRuntimeEvent(adapter, program, expected, tcp);
        else if (mode == L"--breezy-interaction") BreezyInteraction(adapter, program, tcp, false);
        else if (mode == L"--breezy-hwui-interaction") BreezyInteraction(adapter, program, tcp, true);
        else if (mode == L"--breezy-hwui-resize") BreezyHwuiResize(adapter, program, tcp);
        else { Check(mode.empty() || mode == L"--native", "Unknown test mode"); Diagnostic(adapter, program, source, mode == L"--native", tcp, expected); }
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
