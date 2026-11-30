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

class DapInput {
public:
    InputState Next(std::string& payload) {
        if (const auto state = Parse(payload); state != InputState::Waiting) return state;

        char buffer[4096];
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

    HANDLE handle_ = ::GetStdHandle(STD_INPUT_HANDLE);
    bool pipe_ = ::GetFileType(handle_) == FILE_TYPE_PIPE;
    std::string pending_;
};

class DiagnosticSession {
public:
    void Start(DWORD pid) {
        id_ = L"launch-" + std::to_wstring(pid) + L"-" + std::to_wstring(++launch_);
        events_.clear();
        position_ = 0;
    }

    Object Read(const winand::devtools::LiveCapture& live, std::size_t offset) {
        Ingest(live.Output());
        Value::Array page;
        const auto start = (std::min)(offset, events_.size());
        const auto end = (std::min)(start + 200, events_.size());
        page.assign(events_.begin() + start, events_.begin() + end);
        Object body{{L"protocolVersion", Value{1.0}}, {L"sessionId", Value{id_}},
                    {L"events", Value{std::move(page)}}, {L"nextOffset", Value{static_cast<double>(end)}},
                    {L"totalEvents", Value{static_cast<double>(events_.size())}},
                    {L"running", Value{live.Running()}}, {L"truncated", Value{live.Truncated()}}};
        if (!live.Running()) body.emplace(L"exitCode", Value{static_cast<double>(live.ExitCode())});
        return body;
    }

private:
    void Ingest(std::string_view output) {
        constexpr std::string_view prefix = "WINAND_DIAGNOSTIC ";
        for (auto end = output.find('\n', position_); end != output.npos;
             end = output.find('\n', position_)) {
            const auto line = output.substr(position_, end - position_);
            position_ = end + 1;
            if (!line.starts_with(prefix)) continue;
            Value record;
            try {
                record = winand::JsonDeserializer::Deserialize(winand::utf16(line.substr(prefix.size())));
            } catch (const std::runtime_error&) {
                continue;
            }
            auto* fields = std::get_if<Object>(&record.data);
            if (!fields || record.number({L"protocolVersion"}) != 1 ||
                !record.string({L"event"}) || !record.string({L"timestamp"})) continue;
            fields->insert_or_assign(L"sequence", Value{static_cast<double>(events_.size() + 1)});
            fields->insert_or_assign(L"sessionId", Value{id_});
            events_.push_back(std::move(record));
        }
    }

    std::wstring id_;
    Value::Array events_;
    std::size_t launch_ = 0;
    std::size_t position_ = 0;
};

void WriteFrame(Object response) {
    const auto json = winand::JsonSerializer::Serialize(Value{std::move(response)}, 0);
    const auto utf8 = winand::encode_text(json, winand::Encoding::Utf8);
    std::cout << "Content-Length: " << utf8.size() << "\r\n\r\n";
    std::cout.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    std::cout.flush();
}

} // namespace

int winand::devtools::DapAdapter::Run() {
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
        _setmode(_fileno(stdout), _O_BINARY) == -1) return 1;

    winand::devtools::LiveCapture live;
    DiagnosticSession session;
    bool initialized = false;
    double sequence = 0;
    std::string payload;
    DapInput input;
    std::size_t sent_output = 0;
    bool report_exit = false;
    const auto event = [&](std::wstring name, Object body = {}) {
        WriteFrame({{L"seq", Value{++sequence}}, {L"type", Value{std::wstring(L"event")}},
                    {L"event", Value{std::move(name)}}, {L"body", Value{std::move(body)}}});
    };
    for (;;) {
        if (report_exit) {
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
                                  {L"output", Value{winand::decode_text(unsent)}}});
                sent_output += unsent.size();
            }
            if (!live.Running() && sent_output == output.size()) {
                event(L"exited", {{L"exitCode", Value{static_cast<double>(live.ExitCode())}}});
                event(L"terminated");
                report_exit = false;
            }
        }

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
            response.emplace(L"body", Value{Object{{L"supportsConfigurationDoneRequest", Value{true}}}});
        } else if (initialized && *command == L"configurationDone") {
            // Diagnostic launches have no debugger configuration to apply.
        } else if (disconnect) {
            // Disconnect releases the capture handles when the adapter exits.
        } else if (initialized && *command == L"launch") {
            const auto program = request.string({L"arguments", L"program"});
            const auto* no_debug = request.lookup({L"arguments", L"noDebug"});
            const auto* diagnostic = no_debug ? std::get_if<bool>(&no_debug->data) : nullptr;
            if (no_debug && (!diagnostic || !*diagnostic)) {
                error = L"Set noDebug to true for a diagnostic launch. Runtime debugging is unavailable.";
            } else if (!program || program->empty() || program->find(L'\0') != program->npos) {
                error = L"arguments.program must name a packaged executable.";
            } else {
                try {
                    process_name = std::filesystem::path(*program).filename().wstring();
                    live.Launch(*program);
                    session.Start(live.Pid());
                    sent_output = 0;
                    report_exit = true;
                    notify_process = true;
                    response.emplace(L"body", Value{Object{{L"pid", Value{static_cast<double>(live.Pid())}}}});
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && *command == L"winand/jdwpVersion") {
            const auto port = request.number({L"arguments", L"port"}).value_or(0);
            if (!(port >= 1 && port <= 65535 && std::floor(port) == port)) {
                error = L"arguments.port must be a TCP port from 1 to 65535.";
            } else {
                try {
                    response.emplace(L"body", Value{winand::devtools::ReadJdwpVersion(static_cast<unsigned short>(port))});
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
        WriteFrame(std::move(response));
        if (notify_initialized) event(L"initialized");
        if (notify_process)
            event(L"process", {{L"name", Value{std::move(process_name)}},
                               {L"systemProcessId", Value{static_cast<double>(live.Pid())}},
                               {L"isLocalProcess", Value{true}},
                               {L"startMethod", Value{std::wstring(L"launch")}}});
        if (disconnect) return 0;
    }
}
