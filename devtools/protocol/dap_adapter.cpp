#include <winsock2.h>

#include "dap_adapter.h"
#include "json.h"
#include "capture_adapter.h"
#include "live_capture.h"
#include "jdwp.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fcntl.h>
#include <io.h>
#include <iostream>

namespace {

using winand::Value;
using Object = Value::Object;

enum class InputState { Ready, Waiting, End, Invalid };

struct TcpTransport {
    ~TcpTransport() {
        if (peer != INVALID_SOCKET) closesocket(peer);
        if (listener != INVALID_SOCKET) closesocket(listener);
        if (started) WSACleanup();
    }

    bool Accept(unsigned short port) {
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

    bool started = false;
    SOCKET listener = INVALID_SOCKET;
    SOCKET peer = INVALID_SOCKET;
};

class DapInput {
public:
    explicit DapInput(SOCKET socket) : socket_(socket) {}
    InputState Next(std::string& payload) {
        if (const auto state = Parse(payload); state != InputState::Waiting) return state;

        char buffer[4096];
        if (socket_ != INVALID_SOCKET) {
            fd_set readers{};
            FD_SET(socket_, &readers);
            timeval timeout{};
            const int ready = select(0, &readers, nullptr, nullptr, &timeout);
            if (ready == 0) return InputState::Waiting;
            if (ready < 0) return InputState::Invalid;
            const int count = recv(socket_, buffer, sizeof(buffer), 0);
            if (count <= 0) return count == 0 && pending_.empty() ? InputState::End : InputState::Invalid;
            pending_.append(buffer, static_cast<std::size_t>(count));
            return Parse(payload);
        }
        DWORD available = sizeof(buffer);
        if (pipe_) {
            if (!::PeekNamedPipe(handle_, nullptr, 0, nullptr, &available, nullptr))
                return pending_.empty() ? InputState::End : InputState::Invalid;
            if (!available) return InputState::Waiting;
        }

        DWORD count = 0;
        if (!::ReadFile(handle_, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &count, nullptr) || !count)
            return pending_.empty() ? InputState::End : InputState::Invalid;
        pending_.append(buffer, count);
        return Parse(payload);
    }

private:
    InputState Parse(std::string& payload) {
        const auto split = pending_.find("\r\n\r\n");
        if (split == pending_.npos) return pending_.size() < 4096 ? InputState::Waiting : InputState::Invalid;
        if (split >= 4096) return InputState::Invalid;

        constexpr std::string_view prefix = "Content-Length:";
        std::size_t length = 0;
        std::string_view headers(pending_.data(), split + 2);
        while (!headers.empty()) {
            const auto end = headers.find("\r\n");
            auto line = headers.substr(0, end);
            headers.remove_prefix(end + 2);
            if (!line.starts_with(prefix)) continue;
            if (length) return InputState::Invalid;
            line.remove_prefix(prefix.size());
            while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
            const auto parsed = std::from_chars(line.data(), line.data() + line.size(), length);
            if (parsed.ec != std::errc{} || parsed.ptr != line.data() + line.size() ||
                !length || length > 1024 * 1024) return InputState::Invalid;
        }
        if (!length) return InputState::Invalid;
        const auto body = split + 4;
        if (pending_.size() - body < length) return InputState::Waiting;
        payload.assign(pending_.data() + body, length);
        pending_.erase(0, body + length);
        return InputState::Ready;
    }

    SOCKET socket_;
    HANDLE handle_ = ::GetStdHandle(STD_INPUT_HANDLE);
    bool pipe_ = ::GetFileType(handle_) == FILE_TYPE_PIPE;
    std::string pending_;
};

constexpr std::string_view diagnostic_prefix = "WINAND_DIAGNOSTIC ";

Value ParseDiagnostic(std::string_view line) {
    if (!line.starts_with(diagnostic_prefix)) return {};
    try {
        return winand::JsonDeserializer::Deserialize(winand::utf16(line.substr(diagnostic_prefix.size())));
    } catch (const std::runtime_error&) {
        return {};
    }
}

std::wstring FormatConsoleOutput(std::string_view output) {
    std::wstring formatted;
    while (!output.empty()) {
        const auto newline = output.find('\n');
        const auto length = newline == output.npos ? output.size() : newline + 1;
        const auto line = output.substr(0, length);
        output.remove_prefix(length);
        const auto record = ParseDiagnostic(line);
        const auto message = record.string({L"message"});
        if (record.number({L"protocolVersion"}) == 1 && message) {
            formatted += L"[WinAnd";
            if (const auto stage = record.string({L"stage"})) formatted += L" " + *stage;
            formatted += L"]";
            if (const auto module = record.string({L"module"})) formatted += L" " + *module + L":";
            formatted += L" " + *message;
            if (newline != line.npos) formatted += line.ends_with("\r\n") ? L"\r\n" : L"\n";
        } else {
            formatted += winand::decode_text(line);
        }
    }
    return formatted;
}

class DiagnosticSession {
public:
    void Start(DWORD pid) {
        id_ = L"launch-" + std::to_wstring(pid) + L"-" + std::to_wstring(++launch_);
        events_.clear();
        first_failure_.reset();
        position_ = 0;
    }

    Object Read(const winand::devtools::LiveCapture& live, std::size_t offset) {
        Ingest(live.Output());
        Value::Array page;
        const auto start = (std::min)(offset, events_.size());
        const auto end = (std::min)(start + 200, events_.size());
        page.assign(events_.begin() + start, events_.begin() + end);
        auto body = Summary(live);
        body.emplace(L"events", Value{std::move(page)});
        body.emplace(L"nextOffset", Value{static_cast<double>(end)});
        return body;
    }

    Object Export(const winand::devtools::LiveCapture& live, const std::filesystem::path& path) {
        Ingest(live.Output());
        auto summary = Summary(live);
        auto capture = summary;
        capture.emplace(L"events", Value{events_});
        if (!winand::JsonSerializer::Save(path, Value{std::move(capture)}, winand::Encoding::Utf8))
            throw std::runtime_error("Could not write the diagnostic capture");
        return summary;
    }

private:
    Object Summary(const winand::devtools::LiveCapture& live) const {
        Object body{{L"protocolVersion", Value{1.0}}, {L"sessionId", Value{id_}},
                    {L"firstFailure", first_failure_ ? events_[*first_failure_] : Value{nullptr}},
                    {L"totalEvents", Value{static_cast<double>(events_.size())}},
                    {L"running", Value{live.Running()}}, {L"truncated", Value{live.Truncated()}}};
        if (!live.Running()) body.emplace(L"exitCode", Value{static_cast<double>(live.ExitCode())});
        return body;
    }

    void Ingest(std::string_view output) {
        for (auto end = output.find('\n', position_); end != output.npos;
             end = output.find('\n', position_)) {
            const auto line = output.substr(position_, end - position_);
            position_ = end + 1;
            auto record = ParseDiagnostic(line);
            auto* fields = std::get_if<Object>(&record.data);
            if (!fields || record.number({L"protocolVersion"}) != 1 ||
                !record.string({L"event"}) || !record.string({L"timestamp"})) continue;
            fields->insert_or_assign(L"sequence", Value{static_cast<double>(events_.size() + 1)});
            fields->insert_or_assign(L"sessionId", Value{id_});
            if (!first_failure_ && record.string({L"severity"}) == L"error")
                first_failure_ = events_.size();
            events_.push_back(std::move(record));
        }
    }

    std::wstring id_;
    Value::Array events_;
    std::optional<std::size_t> first_failure_;
    std::size_t launch_ = 0;
    std::size_t position_ = 0;
};

bool WriteFrame(SOCKET socket, Object response) {
    const auto json = winand::JsonSerializer::Serialize(Value{std::move(response)}, 0);
    const auto utf8 = winand::encode_text(json, winand::Encoding::Utf8);
    const auto frame = "Content-Length: " + std::to_string(utf8.size()) + "\r\n\r\n" + utf8;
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

} // namespace

int winand::devtools::DapAdapter::Run(bool tcp, unsigned short port) {
    TcpTransport transport;
    if (tcp && !transport.Accept(port)) {
        std::fputs("Could not establish the loopback DAP transport.\n", stderr);
        return 1;
    }
    if (!tcp && (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
                 _setmode(_fileno(stdout), _O_BINARY) == -1)) return 1;

    winand::devtools::LiveCapture live;
    DiagnosticSession session;
    std::unique_ptr<JdwpSession> java;
    bool java_suspended = false;
    bool initialized = false;
    double sequence = 0;
    std::string payload;
    DapInput input(transport.peer);
    bool write_failed = false;
    std::size_t sent_output = 0;
    bool report_exit = false;
    const auto event = [&](std::wstring name, Object body = {}) {
        write_failed |= !WriteFrame(transport.peer, {{L"seq", Value{++sequence}}, {L"type", Value{std::wstring(L"event")}},
                    {L"event", Value{std::move(name)}}, {L"body", Value{std::move(body)}}});
    };
    for (;;) {
        if (report_exit) {
            if (const auto stopped = live.PollDebugStop()) {
                event(L"stopped", {{L"reason", Value{std::wstring(stopped->u.Exception.ExceptionRecord.ExceptionCode ==
                                       EXCEPTION_SINGLE_STEP ? (live.IsBreakpointStop() ? L"instruction breakpoint" : L"step") :
                                       (live.IsBreakpointStop() ? L"breakpoint" : L"entry"))}},
                                   {L"threadId", Value{static_cast<double>(stopped->dwThreadId)}},
                                   {L"allThreadsStopped", Value{true}}});
            }
            live.Poll();
            const auto output = std::string_view(live.Output());
            auto unsent = output.substr(sent_output, 64 * 1024);
            if (live.Running()) {
                const auto newline = unsent.find_last_of('\n');
                if (newline != unsent.npos) unsent = unsent.substr(0, newline + 1);
                else if (unsent.size() < 64 * 1024) unsent = {};
            }
            while (sent_output + unsent.size() < output.size() && !unsent.empty() &&
                   (static_cast<unsigned char>(output[sent_output + unsent.size()]) & 0xc0) == 0x80)
                unsent.remove_suffix(1);
            if (!unsent.empty()) {
                event(L"output", {{L"category", Value{std::wstring(L"console")}},
                                  {L"output", Value{FormatConsoleOutput(unsent)}}});
                sent_output += unsent.size();
            }
            if (!live.Running() && sent_output == output.size()) {
                event(L"exited", {{L"exitCode", Value{static_cast<double>(live.ExitCode())}}});
                event(L"terminated");
                report_exit = false;
            }
        }

        if (write_failed) return 1;
        switch (input.Next(payload)) {
        case InputState::End: return 0;
        case InputState::Invalid: return 1;
        case InputState::Waiting: ::Sleep(10); continue;
        case InputState::Ready: break;
        }
        Value request;
        try {
            request = winand::JsonDeserializer::Deserialize(winand::utf16(payload));
        } catch (const std::exception&) {
            return 1;
        }
        const auto command = request.string({L"command"});
        const auto seq = request.number({L"seq"});
        if (request.string({L"type"}) != L"request" || !command || !seq) return 1;

        Object response{{L"seq", Value{++sequence}}, {L"type", Value{std::wstring(L"response")}},
            {L"request_seq", Value{*seq}}, {L"command", Value{*command}}};
        std::wstring error;
        bool notify_initialized = false;
        bool notify_process = false;
        std::wstring process_name;
        const bool disconnect = *command == L"disconnect";
        if (*command == L"initialize" && !initialized) {
            initialized = true;
            notify_initialized = true;
            response.emplace(L"body", Value{Object{{L"supportsConfigurationDoneRequest", Value{true}}, {L"supportsSteppingGranularity", Value{true}}, {L"supportsInstructionBreakpoints", Value{true}}, {L"supportsDisassembleRequest", Value{true}}, {L"supportsTerminateRequest", Value{true}}}});
        } else if (initialized && *command == L"configurationDone") {
            // Diagnostic launches have no debugger configuration to apply.
        } else if (disconnect || (initialized && *command == L"terminate")) {
            if (!live.StopOwnedLaunch()) error = L"Could not stop the executable launched by WinAnd.";
            if (disconnect && java && java_suspended) {
                try {
                    java->Resume();
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && *command == L"threads" && live.StoppedThread()) {
            Object thread{{L"id", Value{static_cast<double>(live.StoppedThread())}},
                          {L"name", Value{std::wstring(L"Native entry thread")}}};
            response.emplace(L"body", Value{Object{{L"threads", Value{Value::Array{
                Value{std::move(thread)}}}}}});
        } else if (initialized && *command == L"disassemble" && live.StoppedThread()) {
            const auto reference = request.string({L"arguments", L"memoryReference"}).value_or(L"");
            const auto bytes = winand::encode_text(reference, winand::Encoding::Utf8);
            const auto count = request.number({L"arguments", L"instructionCount"}).value_or(0);
            const auto offset = request.number({L"arguments", L"offset"}).value_or(0);
            const auto instruction_offset = request.number({L"arguments", L"instructionOffset"}).value_or(0);
            uint64_t address = 0;
            const auto end = bytes.data() + bytes.size();
            const auto parsed = std::from_chars(bytes.starts_with("0x") ? bytes.data() + 2 : end,
                                                end, address, 16);
            if (!address || parsed.ec != std::errc{} || parsed.ptr != end ||
                !(count >= 1 && count <= 256 && std::floor(count) == count) ||
                offset || !(instruction_offset >= 0 && instruction_offset <= 256 &&
                            std::floor(instruction_offset) == instruction_offset)) {
                error = L"Use a hexadecimal DAP memory reference with a bounded forward instruction range.";
            } else {
                try {
                    Value::Array instructions;
                    const auto decoded = live.Disassemble(address, static_cast<unsigned>(count + instruction_offset));
                    for (auto index = static_cast<size_t>(instruction_offset); index < decoded.size(); ++index) {
                        wchar_t hex[20]{};
                        swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(decoded[index].address));
                        instructions.emplace_back(Object{{L"address", Value{std::wstring(hex)}},
                            {L"instruction", Value{winand::decode_text(decoded[index].text)}}});
                    }
                    response.emplace(L"body", Value{Object{{L"instructions", Value{std::move(instructions)}}}});
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && *command == L"setBreakpoints" && live.StoppedThread()) {
            const auto source = request.string({L"arguments", L"source", L"path"});
            const auto* argument = request.lookup({L"arguments", L"breakpoints"});
            const auto* points = argument ? std::get_if<Value::Array>(&argument->data) : nullptr;
            if (!source || source->empty() || source->find(L'\0') != source->npos || !points || points->size() > 1) {
                error = L"Supply a source path and at most one breakpoint for the stopped native thread.";
            } else {
                Value::Array breaks;
                if (points->empty()) {
                    if (!live.SetInstructionBreakpoint(0)) error = L"Could not clear the native breakpoint.";
                } else {
                    const auto line = points->front().number({L"line"}).value_or(0);
                    const bool valid = line >= 1 && line <= MAXDWORD && std::floor(line) == line;
                    const auto address = valid ? live.ResolveSourceLine(*source, static_cast<DWORD>(line)) : std::nullopt;
                    const bool verified = live.SetInstructionBreakpoint(address.value_or(0), true) && address.has_value();
                    Object breakpoint{{L"verified", Value{verified}}, {L"line", Value{line}}};
                    if (verified) breakpoint.emplace(L"id", Value{1.0});
                    else breakpoint.emplace(L"message", Value{std::wstring(L"No bindable instruction at this source line.")});
                    breaks.emplace_back(std::move(breakpoint));
                }
                response.emplace(L"body", Value{Object{{L"breakpoints", Value{std::move(breaks)}}}});
            }
        } else if (initialized && *command == L"setInstructionBreakpoints" && live.StoppedThread()) {
            const auto* argument = request.lookup({L"arguments", L"breakpoints"});
            const auto* points = argument ? std::get_if<Value::Array>(&argument->data) : nullptr;
            if (!points || points->size() > 1) {
                error = L"Supply zero or one breakpoint for the stopped native thread.";
            } else {
                DWORD64 address = 0;
                if (!points->empty()) {
                    const auto reference = points->front().string({L"instructionReference"}).value_or(L"");
                    const auto offset = points->front().number({L"offset"}).value_or(0);
                    const auto bytes = winand::encode_text(reference, winand::Encoding::Utf8);
                    if (!bytes.starts_with("0x") || offset != 0) {
                        error = L"Use an absolute hexadecimal instruction reference without an offset.";
                    } else {
                        const auto parsed = std::from_chars(bytes.data() + 2, bytes.data() + bytes.size(), address, 16);
                        if (!address || parsed.ec != std::errc{} || parsed.ptr != bytes.data() + bytes.size())
                            error = L"Invalid native breakpoint address.";
                    }
                }
                if (error.empty() && !live.SetInstructionBreakpoint(address))
                    error = L"Could not set the native instruction breakpoint.";
                if (error.empty()) {
                    Value::Array result;
                    if (address) result.emplace_back(Object{{L"verified", Value{true}}, {L"id", Value{1.0}}});
                    response.emplace(L"body", Value{Object{{L"breakpoints", Value{std::move(result)}}}});
                }
            }
        } else if (initialized && *command == L"scopes" && live.StoppedThread()) {
            Value::Array scopes;
            if (request.number({L"arguments", L"frameId"}) == 1)
                scopes.emplace_back(Object{{L"name", Value{std::wstring(L"Registers")}},
                    {L"variablesReference", Value{1.0}}, {L"expensive", Value{false}}});
            response.emplace(L"body", Value{Object{{L"scopes", Value{std::move(scopes)}}}});
        } else if (initialized && live.StoppedThread() &&
                   (*command == L"variables" || *command == L"evaluate")) {
            try {
                const auto registers = live.NativeRegisters();
                const std::pair<const wchar_t*, DWORD64> values[] = {
                    {L"rax", registers.Rax}, {L"rbx", registers.Rbx}, {L"rcx", registers.Rcx}, {L"rdx", registers.Rdx},
                    {L"rsi", registers.Rsi}, {L"rdi", registers.Rdi}, {L"rbp", registers.Rbp}, {L"rsp", registers.Rsp},
                    {L"r8", registers.R8}, {L"r9", registers.R9}, {L"r10", registers.R10}, {L"r11", registers.R11},
                    {L"r12", registers.R12}, {L"r13", registers.R13}, {L"r14", registers.R14}, {L"r15", registers.R15},
                    {L"rip", registers.Rip}, {L"eflags", registers.EFlags},
                };
                Value::Array variables;
                if (*command == L"evaluate") error = L"Watch expressions support current-frame registers such as $rip.";
                const auto expression = request.string({L"arguments", L"expression"});
                const auto frame = request.number({L"arguments", L"frameId"}).value_or(1);
                for (const auto& [name, value] : values) {
                    wchar_t hex[20]{};
                    swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(value));
                    const auto watch = L"$" + std::wstring(name);
                    if (*command == L"variables" && request.number({L"arguments", L"variablesReference"}) == 1) {
                        variables.emplace_back(Object{{L"name", Value{std::wstring(name)}}, {L"value", Value{std::wstring(hex)}},
                            {L"evaluateName", Value{watch}}, {L"variablesReference", Value{0.0}}});
                    } else if (*command == L"evaluate" && frame == 1 && expression == watch) {
                        response.emplace(L"body", Value{Object{{L"result", Value{std::wstring(hex)}},
                            {L"variablesReference", Value{0.0}}}});
                        error.clear();
                        break;
                    }
                }
                if (*command == L"variables")
                    response.emplace(L"body", Value{Object{{L"variables", Value{std::move(variables)}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && *command == L"stackTrace" && live.StoppedThread()) {
            try {
                Value::Array frames;
                for (const auto address : live.NativeStack()) {
                    wchar_t hex[20]{};
                    swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(address));
                    frames.emplace_back(Object{{L"id", Value{static_cast<double>(frames.size() + 1)}},
                        {L"name", Value{std::wstring(hex)}}, {L"instructionPointerReference", Value{std::wstring(hex)}},
                        {L"line", Value{0.0}}, {L"column", Value{0.0}}});
                }
                response.emplace(L"body", Value{Object{{L"stackFrames", Value{std::move(frames)}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && *command == L"next" && live.StoppedThread()) {
            if (request.string({L"arguments", L"granularity"}) != L"instruction")
                error = L"Use instruction granularity for native stepping.";
            else if (!live.ContinueDebugStop(true))
                error = L"Could not single-step the native target.";
        } else if (initialized && *command == L"continue" && live.StoppedThread()) {
            if (!live.ContinueDebugStop()) {
                error = L"Could not resume the native target.";
            } else {
                response.emplace(L"body", Value{Object{{L"allThreadsContinued", Value{true}}}});
            }
        } else if (initialized && *command == L"launch") {
            const auto program = request.string({L"arguments", L"program"});
            const auto java_port = request.number({L"arguments", L"javaPort"}).value_or(0);
            const auto* no_debug = request.lookup({L"arguments", L"noDebug"});
            const auto* diagnostic = no_debug ? std::get_if<bool>(&no_debug->data) : nullptr;
            if (!(java_port >= 0 && java_port <= 65535 && std::floor(java_port) == java_port)) {
                error = L"arguments.javaPort must be an integer TCP port (0 disables JDWP).";
            } else if (no_debug && !diagnostic) {
                error = L"arguments.noDebug must be a boolean.";
            } else if (!program || program->empty() || program->find(L'\0') != program->npos) {
                error = L"arguments.program must name a packaged executable.";
            } else {
                try {
                    process_name = std::filesystem::path(*program).filename().wstring();
                    live.Launch(*program, diagnostic && !*diagnostic, static_cast<unsigned short>(java_port));
                    session.Start(live.Pid());
                    sent_output = 0;
                    report_exit = true;
                    notify_process = true;
                    response.emplace(L"body", Value{Object{{L"pid", Value{static_cast<double>(live.Pid())}}}});
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && (*command == L"winand/jdwpVersion" || *command == L"winand/attachJava")) {
            const auto port = request.number({L"arguments", L"port"}).value_or(0);
            if (!(port >= 1 && port <= 65535 && std::floor(port) == port)) {
                error = L"arguments.port must be a TCP port from 1 to 65535.";
            } else {
                try {
                    if (*command == L"winand/jdwpVersion") {
                        response.emplace(L"body", Value{ReadJdwpVersion(static_cast<unsigned short>(port))});
                    } else if (java) {
                        error = L"A Java target is already attached.";
                    } else {
                        auto attached = std::make_unique<JdwpSession>(static_cast<unsigned short>(port));
                        response.emplace(L"body", Value{attached->Version()});
                        java = std::move(attached);
                    }
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && java &&
                   (*command == L"winand/javaThreads" || *command == L"winand/javaStack")) {
            try {
                if (*command == L"winand/javaThreads")
                    response.emplace(L"body", Value{Object{{L"threads", Value{java->Threads()}}}});
                else
                    response.emplace(L"body", Value{Object{{L"frames", Value{
                        java->Stack(request.string({L"arguments", L"threadId"}).value_or(L""))}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && java &&
                   (*command == L"winand/suspendJava" || *command == L"winand/resumeJava")) {
            const bool suspend = *command == L"winand/suspendJava";
            try {
                if (suspend != java_suspended) {
                    if (suspend) java->Suspend();
                    else java->Resume();
                    java_suspended = suspend;
                }
                response.emplace(L"body", Value{Object{{L"suspended", Value{java_suspended}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && *command == L"winand/exportSession") {
            const auto path = request.string({L"arguments", L"path"});
            if (!live.Pid()) {
                error = L"Launch an executable first.";
            } else if (!path || path->empty() || path->find(L'\0') != path->npos) {
                error = L"arguments.path must name a diagnostic capture file.";
            } else {
                try {
                    live.Poll();
                    response.emplace(L"body", Value{session.Export(live, *path)});
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && *command == L"winand/readSessionEvents") {
            const auto offset = request.number({L"arguments", L"offset"}).value_or(0);
            if (!live.Pid()) {
                error = L"Launch an executable first.";
            } else if (!(offset >= 0 && offset <= 8 * 1024 * 1024 && std::floor(offset) == offset)) {
                error = L"arguments.offset must be a nonnegative event index.";
            } else {
                live.Poll();
                response.emplace(L"body", Value{session.Read(live, static_cast<std::size_t>(offset))});
            }
        } else if (initialized && *command == L"winand/readLiveOutput") {
            const auto offset = request.number({L"arguments", L"offset"}).value_or(0);
            if (!live.Pid()) {
                error = L"Launch an executable first.";
            } else if (!(offset >= 0 && offset <= 8 * 1024 * 1024 && std::floor(offset) == offset)) {
                error = L"arguments.offset must be a nonnegative byte offset.";
            } else {
                live.Poll();
                const auto output = std::string_view(live.Output());
                const auto start = (std::min)(static_cast<std::size_t>(offset), output.size());
                // Page on line boundaries when possible so UTF-8 sequences stay intact.
                auto chunk = output.substr(start, 64 * 1024);
                if (start + chunk.size() < output.size() || live.Running()) {
                    const auto last = chunk.find_last_of('\n');
                    if (last != chunk.npos) chunk = chunk.substr(0, last + 1);
                    else if (chunk.size() < 64 * 1024) chunk = {};
                    else while (!chunk.empty() && start + chunk.size() < output.size() &&
                           (static_cast<unsigned char>(output[start + chunk.size()]) & 0xc0) == 0x80)
                        chunk.remove_suffix(1);
                }
                Object body{{L"text", Value{winand::decode_text(chunk)}},
                            {L"nextOffset", Value{static_cast<double>(start + chunk.size())}},
                            {L"running", Value{live.Running()}},
                            {L"truncated", Value{live.Truncated()}}};
                if (!live.Running()) body.emplace(L"exitCode", Value{static_cast<double>(live.ExitCode())});
                response.emplace(L"body", Value{std::move(body)});
            }
        } else if (initialized && (*command == L"winand/readLaunchLog" || *command == L"winand/readLaunchEvents")) {
            const auto path = request.string({L"arguments", L"path"});
            const double offset = request.number({L"arguments", L"offset"}).value_or(0);
            if (*command == L"winand/readLaunchEvents" &&
                !(offset >= 0 && offset <= 8 * 1024 * 1024 && std::floor(offset) == offset)) {
                error = L"arguments.offset must be a nonnegative event index.";
            } else if (!path || path->empty() || path->find(L'\0') != path->npos) {
                error = L"arguments.path must name a saved launch log.";
            } else {
                try {
                    const winand::devtools::CaptureAdapter adapter;
                    if (*command == L"winand/readLaunchLog") {
                        response.emplace(L"body", Value{Object{{L"text", Value{adapter.ReadText(*path)}}}});
                    } else {
                        const auto capture = adapter.ReadEvents(*path);
                        constexpr std::size_t page_size = 200;
                        const auto start = static_cast<std::size_t>(offset);
                        Value::Array events;
                        for (auto index = start; index < capture.events.size() && events.size() < page_size; ++index) {
                            const auto& event = capture.events[index];
                            events.emplace_back(Object{
                                {L"line", Value{static_cast<double>(event.line)}},
                                {L"message", Value{event.message}},
                                {L"stage", Value{std::wstring(event.stage)}},
                                {L"failure", Value{event.failure}},
                            });
                        }
                        Object body{{L"totalEvents", Value{static_cast<double>(capture.events.size())}},
                                    {L"offset", Value{offset}}};
                        if (start + events.size() < capture.events.size())
                            body.emplace(L"nextOffset", Value{static_cast<double>(start + events.size())});
                        if (capture.first_failure)
                            body.emplace(L"firstFailureIndex", Value{static_cast<double>(*capture.first_failure)});
                        body.emplace(L"events", Value{std::move(events)});
                        response.emplace(L"body", Value{std::move(body)});
                    }
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else {
            error = initialized ? L"Unsupported request." : L"Initialize the adapter first.";
        }
        response.emplace(L"success", Value{error.empty()});
        if (!error.empty()) response.emplace(L"message", Value{std::move(error)});
        if (!WriteFrame(transport.peer, std::move(response))) return 1;
        if (notify_initialized) event(L"initialized");
        if (notify_process)
            event(L"process", {{L"name", Value{std::move(process_name)}},
                               {L"systemProcessId", Value{static_cast<double>(live.Pid())}},
                               {L"isLocalProcess", Value{true}},
                               {L"startMethod", Value{std::wstring(L"launch")}}});
        if (disconnect) return 0;
    }
}
