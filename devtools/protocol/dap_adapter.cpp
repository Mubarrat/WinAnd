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
#include <map>
#include <set>
#include <chrono>
#include <fstream>
#include <regex>
#include <cwctype>
#include <tuple>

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
    bool java_initial_stop = false;
    std::unique_ptr<JdwpListener> java_listener;
    bool break_unhandled = true;
    uint32_t java_exception_request = 0;
    std::optional<JdwpEvent> java_exception;
    std::map<double, std::pair<uint64_t, unsigned>> java_objects;
    double next_object = 2000000000;
    std::map<uint64_t, double> java_thread_ids;
    std::map<double, uint64_t> java_threads;
    std::map<double, std::wstring> java_names;
    std::map<double, Value::Object> java_frames;
    double next_java_thread = 1000000000, next_java_frame = 1000000000;
    uint32_t java_step = 0;
    std::vector<std::pair<unsigned, uint64_t>> java_holds;
    std::vector<std::filesystem::path> java_roots;
    struct JavaBreakpoint {
        double id;
        unsigned line;
        std::wstring signature;
        std::vector<uint32_t> requests;
        std::set<std::tuple<uint64_t, uint64_t, uint64_t>> bound;
    };
    struct JavaSource { uint32_t prepare = 0, inner_prepare = 0; std::vector<JavaBreakpoint> points; };
    std::map<std::wstring, JavaSource> java_sources;
    double next_breakpoint_id = 2;
    bool initialized = false;
    double sequence = 0;
    std::string payload;
    DapInput input(transport.peer);
    bool write_failed = false;
    std::size_t sent_output = 0;
    bool report_exit = false;
    bool stop_on_entry = true;
    bool configuration_done = false;
    bool waiting_at_loader = false;
    struct SourceBreakpoint { double id; DWORD line; DWORD64 address = 0; };
    std::map<std::wstring, std::vector<SourceBreakpoint>> native_sources;
    std::set<DWORD64> native_bound;
    std::map<double, DWORD> native_register_frames;
    std::map<double, std::pair<DWORD, unsigned>> native_local_frames;
    std::map<double, double> native_local_refs;
    double next_native_local = 500000000;
    double next_native_frame = 1;
    const auto event = [&](std::wstring name, Object body = {}) {
        write_failed |= !WriteFrame(transport.peer, {{L"seq", Value{++sequence}}, {L"type", Value{std::wstring(L"event")}},
                    {L"event", Value{std::move(name)}}, {L"body", Value{std::move(body)}}});
    };
    const auto bind_source = [&](bool notify = true) {
        if (!live.StoppedThread()) return;
        std::set<DWORD64> wanted;
        for (auto& [path, points] : native_sources) for (auto& point : points) {
            const auto previous = point.address;
            if (point.address && !live.HasSourceBreakpoint(point.address)) point.address = 0;
            if (!point.address) {
                const auto address = live.ResolveSourceLine(path, point.line);
                if (address && live.SetSourceBreakpoint(*address, true)) point.address = *address;
            }
            if (point.address) wanted.insert(point.address);
            if (notify && previous != point.address) event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}},
                {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{point.address != 0}}, {L"line", Value{double(point.line)}}}}}});
        }
        for (auto address : native_bound) if (!wanted.count(address) && !live.SetSourceBreakpoint(address, false)) wanted.insert(address);
        native_bound = std::move(wanted);
    };
    const auto java_id = [&](uint64_t raw) {
        const auto old = java_thread_ids.find(raw);
        if (old != java_thread_ids.end()) return old->second;
        const auto id = next_java_thread++;
        java_thread_ids.emplace(raw, id);
        java_threads.emplace(id, raw);
        java_names.emplace(id, L"Java " + JdwpSession::FormatId(raw));
        return id;
    };
    const auto refresh_java_threads = [&] {
        if (!java || live.StoppedThread()) return;
        std::set<double> active;
        for (const auto& thread : java->Threads()) {
            const auto raw = JdwpSession::ParseId(thread.string({L"id"}).value_or(L""));
            const auto id = java_id(raw);
            java_names[id] = L"Java: " + thread.string({L"name"}).value_or(JdwpSession::FormatId(raw));
            active.insert(id);
        }
        for (auto it = java_names.begin(); it != java_names.end();) {
            if (active.count(it->first)) { ++it; continue; }
            java_thread_ids.erase(java_threads.at(it->first)); java_threads.erase(it->first);
            it = java_names.erase(it);
        }
    };
    const auto expand_references = [&](Value::Array values) {
        for (auto& value : values) {
            auto* fields = std::get_if<Object>(&value.data);
            if (!fields) continue;
            auto id = value.string({L"objectId"}); auto tag = value.number({L"objectTag"});
            if (id && tag && java_objects.size() < 100000) {
                auto reference = next_object++;
                java_objects.emplace(reference, std::make_pair(JdwpSession::ParseId(*id), static_cast<unsigned>(*tag)));
                (*fields)[L"variablesReference"] = Value{reference};
                try {
                    auto count = java->ChildCount(JdwpSession::ParseId(*id), static_cast<unsigned>(*tag));
                    (*fields)[*tag == '[' ? L"indexedVariables" : L"namedVariables"] = Value{double(count)};
                } catch (const std::exception&) {}
            }
            fields->erase(L"objectId"); fields->erase(L"objectTag");
        }
        return values;
    };
    const auto configure_java_exception = [&] {
        if (!java) return;
        if (java_exception_request) { java->Clear(4, java_exception_request); java_exception_request = 0; }
        if (break_unhandled) java_exception_request = java->Exceptions(false, true);
    };
    const auto resume_java = [&] {
        if (!java || live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before issuing a JDWP command.");
        while (!java_holds.empty()) {
            const auto [policy, thread] = java_holds.back();
            if (policy == 2) java->Resume(); else if (policy == 1) java->ResumeThread(thread);
            java_holds.pop_back();
        }
        java_suspended = false; java_initial_stop = false; java_frames.clear(); java_objects.clear(); java_exception.reset();
    };
    const auto java_signature = [&](const std::wstring& file) {
        const auto path = std::filesystem::path(file);
        std::wstring package;
        std::ifstream source(path, std::ios::binary);
        if (source) {
            std::string text(65536, '\0'); source.read(text.data(), static_cast<std::streamsize>(text.size())); text.resize(static_cast<size_t>(source.gcount()));
            std::smatch match;
            if (std::regex_search(text, match, std::regex(R"(\bpackage\s+([A-Za-z_$][\w$]*(?:\.[A-Za-z_$][\w$]*)*)\s*;)"))) {
                package = winand::decode_text(match[1].str());
                std::replace(package.begin(), package.end(), L'.', L'/'); package += L"/";
            }
        } else {
            auto relative = path;
            for (const auto& root : java_roots) {
                auto candidate = path.lexically_relative(root);
                if (!candidate.empty() && *candidate.begin() != L"..") { relative = candidate; break; }
            }
            if (!relative.is_absolute()) {
                package = relative.parent_path().generic_wstring(); if (!package.empty()) package += L"/";
            }
        }
        return L"L" + package + path.stem().wstring() + L";";
    };
    const auto bind_java = [&](JavaSource& source, const std::wstring& prepared = L"") {
        if (!java || live.StoppedThread() || source.points.empty()) return;
        auto outer = source.points.front().signature;
        auto pattern = outer.substr(1, outer.size() - 2);
        std::replace(pattern.begin(), pattern.end(), L'/', L'.');
        if (!source.prepare) source.prepare = java->ClassPrepare(pattern);
        if (!source.inner_prepare) source.inner_prepare = java->ClassPrepare(pattern + L"$*");
        std::vector<std::wstring> signatures;
        if (prepared.empty()) {
            signatures.push_back(outer);
            auto nested = java->LoadedNestedClasses(outer);
            signatures.insert(signatures.end(), nested.begin(), nested.end());
        } else if (prepared == outer || prepared.starts_with(outer.substr(0, outer.size()-1) + L"$")) signatures.push_back(prepared);
        for (auto& point : source.points) for (const auto& signature : signatures) {
            for (const auto& location : java->ResolveLine(signature, point.line)) {
                const auto key = std::make_tuple(location.type, location.method, location.index);
                if (point.bound.count(key)) continue;
                point.requests.push_back(java->Breakpoint(location)); point.bound.insert(key);
            }
        }
    };
    const auto bind_all_java = [&] {
        for (auto& [path, source] : java_sources) {
            bind_java(source);
            for (const auto& point : source.points) if (!point.requests.empty())
                event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}}, {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{true}}, {L"line", Value{double(point.line)}}}}}});
        }
    };
    const auto java_stop = [&](uint64_t thread, const std::wstring& reason, bool all) {
        event(L"stopped", {{L"reason", Value{reason}}, {L"threadId", Value{java_id(thread)}}, {L"allThreadsStopped", Value{false}}, {L"description", Value{std::wstring(all ? L"Java VM suspended" : L"Java thread suspended")}}});
    };
    const auto report_java_error = [&](const std::exception& failure) {
        event(L"output", {{L"category", Value{std::wstring(L"stderr")}}, {L"output", Value{L"JDWP: " + winand::decode_text(failure.what()) + L"\n"}}});
    };
    const auto poll_java = [&] {
        if (live.StoppedThread()) return;
        if (!java && java_listener && live.Running() && configuration_done) {
            try {
                java = java_listener->Poll(live.Pid());
                if (java) { java_listener.reset(); configure_java_exception(); bind_all_java(); refresh_java_threads(); }
            } catch (const std::exception& failure) { report_java_error(failure); }
        }
        if (!java) return;
        try {
            const auto events = java->PollEvents();
            if (events.empty()) return;
            const auto policy = events.front().policy;
            uint64_t thread = 0; std::wstring reason; bool entry = false, death = false;
            std::optional<JdwpEvent> exception;
            for (const auto& e : events) {
                if (e.thread && !thread) thread = e.thread;
                if (e.kind == 90) { entry = true; if (stop_on_entry) { reason = L"entry"; thread = e.thread; } }
                if (e.kind == 99) death = true;
                if (e.kind == 1 && e.request == java_step) { if (reason != L"breakpoint") { reason = L"step"; thread = e.thread; } }
                if (e.kind == 2) { reason = L"breakpoint"; thread = e.thread; }
                if (e.kind == 4 && e.request == java_exception_request && !e.catch_location.type) { exception = e; }
                if (e.kind == 8) {
                    for (auto& [path, source] : java_sources) {
                        try { bind_java(source, e.signature); } catch (const std::exception& failure) { report_java_error(failure); }
                        for (const auto& point : source.points) if (!point.requests.empty())
                            event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}}, {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{true}}, {L"line", Value{double(point.line)}}}}}});
                    }
                }
            }
            if (exception) { reason = L"exception"; thread = exception->thread; }
            if (death) { java.reset(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0; return; }
            if (policy) {
                java_holds.emplace_back(policy, thread); java_suspended = true;
                if (!reason.empty() && thread) {
                    if (java_step) { java->Clear(1, java_step); java_step = 0; }
                    java_frames.clear(); java_objects.clear(); java_exception = exception; java_stop(thread, reason, policy == 2);
                } else if (entry && !configuration_done) java_initial_stop = true;
                else {
                    if (policy == 2) java->Resume(); else if (thread) java->ResumeThread(thread);
                    java_holds.pop_back(); java_suspended = !java_holds.empty();
                }
            }
        } catch (const std::exception& failure) {
            report_java_error(failure);
            try { java->Dispose(); } catch (const std::exception&) {}
            java.reset(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0;
        }
    };
    for (;;) {
        if (report_exit) {
            try {
            if (const auto stopped = live.PollDebugStop(!native_sources.empty() || !native_bound.empty())) {
                native_register_frames.clear(); native_local_frames.clear(); native_local_refs.clear();
                bind_source();
                if (stopped->dwDebugEventCode == LOAD_DLL_DEBUG_EVENT) {
                    if (!live.ContinueDebugStop()) return 1;
                } else if (!stop_on_entry && !live.IsBreakpointStop() && !live.IsExceptionStop() &&
                           stopped->u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                    if (configuration_done) {
                        if (!live.ContinueDebugStop()) return 1;
                    } else {
                        waiting_at_loader = true;
                    }
                } else {
                event(L"stopped", {{L"reason", Value{std::wstring(live.IsExceptionStop() ? L"exception" : live.IsBreakpointStop() ? L"breakpoint" : live.IsStepStop() ? L"step" : L"entry")}},
                                   {L"threadId", Value{static_cast<double>(stopped->dwThreadId)}},
                                   {L"allThreadsStopped", Value{true}}});
                }
            }
            } catch (const std::exception& failure) {
                event(L"output", {{L"category", Value{std::wstring(L"stderr")}}, {L"output", Value{L"Native debugger: " + winand::decode_text(failure.what()) + L"\n"}}});
                if (live.StoppedThread()) event(L"stopped", {{L"reason", Value{std::wstring(L"exception")}}, {L"threadId", Value{double(live.StoppedThread())}}, {L"allThreadsStopped", Value{true}}});
                else { live.StopOwnedLaunch(); }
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
                java_listener.reset(); java.reset(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0;
            }
        }

        poll_java();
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
        const auto requested_thread = request.number({L"arguments", L"threadId"}).value_or(0);
        const auto java_thread = java_threads.find(requested_thread);
        const auto java_frame_id = request.number({L"arguments", L"frameId"}).value_or(0);
        bool notify_java_pause = false;
        uint64_t paused_java_thread = 0;
        if (*command == L"initialize" && !initialized) {
            initialized = true;
            notify_initialized = true;
            response.emplace(L"body", Value{Object{{L"supportsConfigurationDoneRequest", Value{true}}, {L"supportsSteppingGranularity", Value{true}}, {L"supportsInstructionBreakpoints", Value{true}}, {L"supportsDisassembleRequest", Value{true}}, {L"supportsTerminateRequest", Value{true}}, {L"supportsExceptionInfoRequest", Value{true}}, {L"exceptionBreakpointFilters", Value{Value::Array{Value{Object{{L"filter", Value{std::wstring(L"uncaught")}}, {L"label", Value{std::wstring(L"Uncaught Exceptions (Native and Java)")}}, {L"default", Value{true}}}}}}}}});
        } else if (initialized && *command == L"setExceptionBreakpoints") {
            const auto* value = request.lookup({L"arguments", L"filters"});
            const auto* filters = value ? std::get_if<Value::Array>(&value->data) : nullptr;
            if (!filters) error = L"Supply exception breakpoint filters.";
            else if (java && live.StoppedThread()) error = L"Resume the native stop before updating Java exception filters.";
            else {
                break_unhandled = false;
                for (const auto& filter : *filters) if (const auto* name = std::get_if<std::wstring>(&filter.data)) if (*name == L"uncaught") break_unhandled = true;
                live.BreakOnUnhandledException(break_unhandled);
                try { configure_java_exception(); } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
            }
        } else if (initialized && *command == L"exceptionInfo") {
            try {
                if (java && java_exception && java_thread != java_threads.end() && java_exception->thread == java_thread->second && !live.StoppedThread()) {
                    auto signature = java->ObjectSignature(java_exception->exception);
                    response.emplace(L"body", Value{Object{{L"exceptionId", Value{signature}}, {L"description", Value{L"Uncaught Java exception: " + signature}}, {L"breakMode", Value{std::wstring(L"unhandled")}}}});
                } else if (auto info = live.ExceptionInfo(); info && (!requested_thread || requested_thread == live.StoppedThread())) {
                    wchar_t hex[20]{}; swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(info->ExceptionRecord.ExceptionCode));
                    response.emplace(L"body", Value{Object{{L"exceptionId", Value{std::wstring(hex)}}, {L"description", Value{L"Unhandled Windows exception " + std::wstring(hex)}}, {L"breakMode", Value{std::wstring(L"unhandled")}}}});
                } else error = L"No current unhandled exception.";
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"configurationDone") {
            configuration_done = true;
            if (java_initial_stop && !live.StoppedThread()) { try { resume_java(); } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); } }
            if (waiting_at_loader) {
                waiting_at_loader = false;
                if (!live.ContinueDebugStop()) error = L"Could not resume from the Windows loader.";
            }
        } else if (disconnect || (initialized && *command == L"terminate")) {
            if (!live.StopOwnedLaunch()) error = L"Could not stop the executable launched by WinAnd.";
            java_listener.reset();
            if (java && !live.StoppedThread()) {
                try { java->Dispose(); } catch (const std::exception&) {}
            }
            java.reset(); java_suspended = false; java_holds.clear(); java_exception_request = 0; java_exception.reset(); java_objects.clear();
        } else if (initialized && *command == L"threads") {
            Value::Array threads;
            for (auto id : live.NativeThreads()) threads.emplace_back(Object{{L"id", Value{double(id)}}, {L"name", Value{L"Native thread " + std::to_wstring(id)}}});
            if (java && !live.StoppedThread()) { try { refresh_java_threads(); } catch (const std::exception& failure) { report_java_error(failure); } }
            for (const auto& [id, name] : java_names) threads.emplace_back(Object{{L"id", Value{id}}, {L"name", Value{name}}});
            response.emplace(L"body", Value{Object{{L"threads", Value{std::move(threads)}}}});
        } else if (initialized && java && java_thread != java_threads.end() && (*command == L"next" || *command == L"stepIn" || *command == L"stepOut" || *command == L"continue" || *command == L"pause" || *command == L"stackTrace")) {
            try {
                if (live.StoppedThread()) throw std::runtime_error("The Windows debug event freezes the JDWP transport. Resume the native thread first.");
                const auto raw = java_thread->second;
                if (*command == L"stackTrace") {
                    if (!java_suspended) throw std::runtime_error("Suspend Java before reading its stack.");
                    Value::Array frames;
                    auto stack = java->Stack(JdwpSession::FormatId(raw));
                    const auto start = request.number({L"arguments", L"startFrame"}).value_or(0);
                    const auto levels = request.number({L"arguments", L"levels"}).value_or(0);
                    if (!(start >= 0 && start <= 4096 && std::floor(start) == start && levels >= 0 && levels <= 4096 && std::floor(levels) == levels)) throw std::runtime_error("Invalid stack range");
                    for (size_t i = static_cast<size_t>(start); i < stack.size() && (!levels || frames.size() < levels); ++i) {
                        auto frame = std::get<Object>(stack[i].data);
                        const auto id = next_java_frame++;
                        java_frames.emplace(id, frame);
                        frame[L"id"] = Value{id}; frame[L"column"] = Value{1.0};
                        if (const auto path = stack[i].string({L"source", L"path"})) {
                            for (const auto& root : java_roots) {
                                std::error_code ec; const auto candidate = root / *path;
                                if (std::filesystem::is_regular_file(candidate, ec)) {
                                    frame[L"source"] = Value{Object{{L"name", Value{candidate.filename().wstring()}}, {L"path", Value{candidate.wstring()}}}}; break;
                                }
                            }
                        }
                        frames.emplace_back(std::move(frame));
                    }
                    response.emplace(L"body", Value{Object{{L"stackFrames", Value{std::move(frames)}}, {L"totalFrames", Value{double(stack.size())}}}});
                } else if (*command == L"pause") {
                    if (!java_suspended) { java->Suspend(); java_holds.emplace_back(2, raw); java_suspended = true; notify_java_pause = true; paused_java_thread = raw; }
                } else {
                    if (!java_suspended) throw std::runtime_error("Java is not suspended.");
                    if (java_step) { java->Clear(1, java_step); java_step = 0; }
                    if (*command != L"continue") {
                        const unsigned depth = *command == L"stepIn" ? 0 : *command == L"next" ? 1 : 2;
                        java_step = java->Step(raw, depth, request.string({L"arguments", L"granularity"}) == L"instruction");
                    }
                    resume_java();
                    if (*command == L"continue") response.emplace(L"body", Value{Object{{L"allThreadsContinued", Value{false}}}});
                }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"scopes" && java_frames.count(java_frame_id)) {
            response.emplace(L"body", Value{Object{{L"scopes", Value{Value::Array{Value{Object{{L"name", Value{std::wstring(L"Locals")}}, {L"variablesReference", Value{java_frame_id}}, {L"expensive", Value{false}}}}}}}}});
        } else if (initialized && java && *command == L"variables" && java_frames.count(request.number({L"arguments", L"variablesReference"}).value_or(0))) {
            try {
                if (live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before reading Java locals.");
                const auto& frame = java_frames.at(request.number({L"arguments", L"variablesReference"}).value());
                const Value value{frame};
                const auto id = [&](const wchar_t* key) { return JdwpSession::ParseId(value.string({key}).value_or(L"")); };
                response.emplace(L"body", Value{Object{{L"variables", Value{expand_references(java->Locals(id(L"threadId"), id(L"id"), id(L"typeId"), id(L"methodId"), id(L"codeIndex")))}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }

        } else if (initialized && java && *command == L"variables" && java_objects.count(request.number({L"arguments", L"variablesReference"}).value_or(0))) {
            try {
                if (!java_suspended || live.StoppedThread()) throw std::runtime_error("Java is not available for inspection.");
                const auto [object, tag] = java_objects.at(request.number({L"arguments", L"variablesReference"}).value());
                auto start = request.number({L"arguments", L"start"}).value_or(0), count = request.number({L"arguments", L"count"}).value_or(100);
                if (!(start >= 0 && start <= 2147483647 && std::floor(start) == start && count >= 0 && count <= 1000 && std::floor(count) == count)) throw std::runtime_error("Invalid variable range");
                response.emplace(L"body", Value{Object{{L"variables", Value{expand_references(java->ExpandObject(object, tag, static_cast<unsigned>(start), count ? static_cast<unsigned>(count) : 100))}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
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
        } else if (initialized && *command == L"setBreakpoints") {
            const auto source = request.string({L"arguments", L"source", L"path"});
            const auto* argument = request.lookup({L"arguments", L"breakpoints"});
            const auto* points = argument ? std::get_if<Value::Array>(&argument->data) : nullptr;
            if (source && !source->empty() && source->find(L'\0') == source->npos && std::filesystem::path(*source).extension() == L".java" && points && points->size() <= 1024) {
                try {
                    auto& target = java_sources[*source];
                    if (java && live.StoppedThread()) throw std::runtime_error("Resume the native stop before changing Java breakpoints.");
                    if (java) {
                        for (const auto& point : target.points) for (auto id : point.requests) java->Clear(2, id);
                        if (target.prepare) java->Clear(8, target.prepare);
                        if (target.inner_prepare) java->Clear(8, target.inner_prepare);
                    }
                    target = JavaSource{};
                    Value::Array breaks;
                    std::vector<double> order;
                    for (const auto& point : *points) {
                        const auto line = point.number({L"line"}).value_or(0);
                        if (!(line >= 1 && line <= MAXDWORD && std::floor(line) == line) || point.string({L"condition"}) || point.string({L"hitCondition"}) || point.string({L"logMessage"})) { order.push_back(0); continue; }
                        const auto id = next_breakpoint_id++;
                        target.points.push_back(JavaBreakpoint{id, static_cast<unsigned>(line), java_signature(*source), {}, {}});
                        order.push_back(id);
                    }
                    if (java) bind_java(target);
                    for (size_t i = 0, valid = 0; i < order.size(); ++i) {
                        if (!order[i]) breaks.emplace_back(Object{{L"verified", Value{false}}, {L"line", Value{(*points)[i].number({L"line"}).value_or(0)}}, {L"message", Value{std::wstring(L"Invalid line or unsupported breakpoint condition.")}}});
                        else { const auto& point = target.points[valid++]; breaks.emplace_back(Object{{L"id", Value{point.id}}, {L"line", Value{double(point.line)}}, {L"verified", Value{!point.requests.empty()}}}); }
                    }
                    response.emplace(L"body", Value{Object{{L"breakpoints", Value{std::move(breaks)}}}});
                } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
            } else if (!source || source->empty() || source->find(L'\0') != source->npos || !points || points->size() > 1024) {
                error = L"Supply a source path and up to 1024 breakpoints.";
            } else {
                try {
                    auto& target = native_sources[*source];
                    auto old = std::move(target); target.clear();
                    std::vector<double> order;
                    for (const auto& point : *points) {
                        const auto line = point.number({L"line"}).value_or(0);
                        if (!(line >= 1 && line <= MAXDWORD && std::floor(line) == line) || point.string({L"condition"}) || point.string({L"hitCondition"}) || point.string({L"logMessage"})) { order.push_back(0); continue; }
                        auto found = std::find_if(old.begin(), old.end(), [&](const auto& p) { return p.line == line; });
                        auto next = found == old.end() ? SourceBreakpoint{next_breakpoint_id++, static_cast<DWORD>(line)} : *found;
                        target.push_back(next); order.push_back(next.id);
                    }
                    bind_source(false);
                    Value::Array breaks;
                    for (size_t i = 0, valid = 0; i < order.size(); ++i) {
                        if (!order[i]) breaks.emplace_back(Object{{L"verified", Value{false}}, {L"line", Value{(*points)[i].number({L"line"}).value_or(0)}}, {L"message", Value{std::wstring(L"Invalid line or unsupported breakpoint condition.")}}});
                        else {
                            const auto& point = target[valid++];
                            Object result{{L"id", Value{point.id}}, {L"line", Value{double(point.line)}}, {L"verified", Value{point.address != 0}}};
                            if (!point.address) result.emplace(L"message", Value{std::wstring(L"Waiting for a native stop and matching loaded PDB.")});
                            breaks.emplace_back(std::move(result));
                        }
                    }
                    response.emplace(L"body", Value{Object{{L"breakpoints", Value{std::move(breaks)}}}});
                } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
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
            if (native_local_refs.count(java_frame_id)) scopes.emplace_back(Object{{L"name", Value{std::wstring(L"Locals")}}, {L"variablesReference", Value{native_local_refs.at(java_frame_id)}}, {L"expensive", Value{false}}});
            if (native_register_frames.count(java_frame_id))
                scopes.emplace_back(Object{{L"name", Value{std::wstring(L"Registers")}},
                    {L"variablesReference", Value{java_frame_id}}, {L"expensive", Value{false}}});
            response.emplace(L"body", Value{Object{{L"scopes", Value{std::move(scopes)}}}});
        } else if (initialized && live.StoppedThread() && *command == L"variables" && native_local_frames.count(request.number({L"arguments", L"variablesReference"}).value_or(0))) {
            try {
                const auto [thread, depth] = native_local_frames.at(request.number({L"arguments", L"variablesReference"}).value());
                Value::Array variables;
                for (auto& local : live.NativeLocals(thread, depth)) variables.emplace_back(Object{{L"name", Value{local.name}}, {L"value", Value{local.value}}, {L"variablesReference", Value{0.0}}});
                response.emplace(L"body", Value{Object{{L"variables", Value{std::move(variables)}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && live.StoppedThread() &&
                   (*command == L"variables" || *command == L"evaluate")) {
            try {
                const auto reference = *command == L"variables" ? request.number({L"arguments", L"variablesReference"}).value_or(0) : java_frame_id;
                const auto target = native_register_frames.find(reference);
                if (target == native_register_frames.end()) throw std::runtime_error("Select a current native top frame.");
                const auto registers = live.NativeRegisters(target->second);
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
                const auto frame = java_frame_id;
                for (const auto& [name, value] : values) {
                    wchar_t hex[20]{};
                    swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(value));
                    const auto watch = L"$" + std::wstring(name);
                    if (*command == L"variables") {
                        variables.emplace_back(Object{{L"name", Value{std::wstring(name)}}, {L"value", Value{std::wstring(hex)}},
                            {L"evaluateName", Value{watch}}, {L"variablesReference", Value{0.0}}});
                    } else if (*command == L"evaluate" && native_register_frames.count(frame) && expression == watch) {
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
                if (!(requested_thread >= 0 && requested_thread <= MAXDWORD && std::floor(requested_thread) == requested_thread)) throw std::runtime_error("Invalid native thread ID.");
                const auto id = requested_thread ? static_cast<DWORD>(requested_thread) : live.StoppedThread();
                const auto stack = live.NativeStack(id);
                const auto start = request.number({L"arguments", L"startFrame"}).value_or(0);
                const auto levels = request.number({L"arguments", L"levels"}).value_or(0);
                if (!(start >= 0 && start <= 4096 && std::floor(start) == start && levels >= 0 && levels <= 4096 && std::floor(levels) == levels)) throw std::runtime_error("Invalid stack range");
                for (size_t index = static_cast<size_t>(start); index < stack.size() && (!levels || frames.size() < levels); ++index) {
                    const auto address = stack[index];
                    const auto source_address = index && address ? address - 1 : address;
                    wchar_t hex[20]{};
                    swprintf_s(hex, L"0x%llx", static_cast<unsigned long long>(address));
                    const auto frame_id = next_native_frame++;
                    if (!index) native_register_frames[frame_id] = id;
                    const auto local_ref = next_native_local++;
                    native_local_refs[frame_id] = local_ref; native_local_frames[local_ref] = {id, static_cast<unsigned>(index)};
                    const auto function = live.NativeFunction(source_address);
                    Object frame{{L"id", Value{frame_id}}, {L"name", Value{function.empty() ? std::wstring(hex) : function}}, {L"instructionPointerReference", Value{std::wstring(hex)}}, {L"line", Value{0.0}}, {L"column", Value{0.0}}};
                    if (const auto source = live.NativeSource(source_address)) {
                        const auto filename = std::filesystem::path(source->first).filename().wstring();
                        if (function.empty()) frame[L"name"] = Value{filename};
                        frame[L"line"] = Value{static_cast<double>(source->second)};
                        frame[L"column"] = Value{1.0};
                        frame.emplace(L"source", Value{Object{{L"name", Value{filename}}, {L"path", Value{source->first}}}});
                    }
                    frames.emplace_back(std::move(frame));
                }
                response.emplace(L"body", Value{Object{{L"stackFrames", Value{std::move(frames)}}, {L"totalFrames", Value{double(stack.size())}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && (*command == L"next" || *command == L"stepIn" || *command == L"stepOut") && live.StoppedThread()) {
            try {
                if (requested_thread && requested_thread != live.StoppedThread()) throw std::runtime_error("Select the stopped native thread.");
                const auto mode = *command == L"stepIn" ? NativeStep::Into : *command == L"next" ? NativeStep::Over : NativeStep::Out;
                if (!live.Step(mode, request.string({L"arguments", L"granularity"}) == L"instruction")) error = L"Could not start native step (step-out requires an unwindable caller).";
                else { native_register_frames.clear(); native_local_frames.clear(); native_local_refs.clear(); }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"continue" && live.StoppedThread()) {
            if (requested_thread && requested_thread != live.StoppedThread()) error = L"Select the stopped native thread.";
            else if (!live.ContinueDebugStop()) error = L"Could not resume the native target.";
            else { native_register_frames.clear(); native_local_frames.clear(); native_local_refs.clear(); response.emplace(L"body", Value{Object{{L"allThreadsContinued", Value{!java_suspended}}}}); }
        } else if (initialized && *command == L"launch") {
            const auto program = request.string({L"arguments", L"program"});
            const bool mixed = request.boolean({L"arguments", L"mixedDebug"}).value_or(true);
            const auto* no_debug = request.lookup({L"arguments", L"noDebug"});
            const auto* diagnostic = no_debug ? std::get_if<bool>(&no_debug->data) : nullptr;
            if (request.lookup({L"arguments", L"javaPort"})) {
                error = L"Remove javaPort: mixed debugging uses a private debugger-owned listener automatically.";
            } else if (no_debug && !diagnostic) {
                error = L"arguments.noDebug must be a boolean.";
            } else if (!program || program->empty() || program->find(L'\0') != program->npos) {
                error = L"arguments.program must name a packaged executable.";
            } else {
                try {
                    process_name = std::filesystem::path(*program).filename().wstring();
                    stop_on_entry = request.boolean({L"arguments", L"stopOnEntry"}).value_or(true);
                    waiting_at_loader = false;
                    const auto* roots_value = request.lookup({L"arguments", L"javaSourcePaths"});
                    java_roots.clear();
                    if (roots_value) {
                        const auto* roots = std::get_if<Value::Array>(&roots_value->data);
                        if (!roots) throw std::runtime_error("javaSourcePaths must be an array of paths");
                        for (const auto& root : *roots) { const auto* path = std::get_if<std::wstring>(&root.data); if (!path) throw std::runtime_error("Invalid Java source path"); java_roots.emplace_back(*path); }
                    }
                    if (live.Running()) throw std::runtime_error("A launch is already running.");
                    if (java) throw std::runtime_error("A Java session is already attached.");
                    native_register_frames.clear(); native_local_frames.clear(); native_local_refs.clear(); native_bound.clear();
                    for (auto& [path, points] : native_sources) for (auto& point : points) point.address = 0;
                    for (auto& [path, source] : java_sources) { source.prepare = source.inner_prepare = 0; for (auto& point : source.points) { point.requests.clear(); point.bound.clear(); } }
                    const bool debugging = !(diagnostic && *diagnostic);
                    std::unique_ptr<JdwpListener> listener;
                    if (debugging && mixed) listener = std::make_unique<JdwpListener>();
                    live.Launch(*program, debugging, listener ? listener->Port() : 0, request.string({L"arguments", L"symbolPath"}).value_or(L""));
                    java_listener = std::move(listener); java_exception_request = 0;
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
                    if (live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before connecting to JDWP.");
                    if (*command == L"winand/jdwpVersion") {
                        response.emplace(L"body", Value{ReadJdwpVersion(static_cast<unsigned short>(port))});
                    } else if (java) {
                        error = L"A Java target is already attached.";
                    } else {
                        auto attached = std::make_unique<JdwpSession>(static_cast<unsigned short>(port));
                        response.emplace(L"body", Value{attached->Version()});
                        java = std::move(attached);
                        java_listener.reset(); configure_java_exception(); bind_all_java(); refresh_java_threads();
                    }
                } catch (const std::exception& failure) {
                    error = winand::decode_text(failure.what());
                }
            }
        } else if (initialized && java &&
                   (*command == L"winand/javaThreads" || *command == L"winand/javaStack")) {
            try {
                if (live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before issuing JDWP commands.");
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
                if (live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before issuing JDWP commands.");
                if (suspend != java_suspended) {
                    if (suspend) { java->Suspend(); java_holds.emplace_back(2, 0); java_suspended = true; }
                    else resume_java();
                }
                response.emplace(L"body", Value{Object{{L"suspended", Value{java_suspended}}}});
            } catch (const std::exception& failure) {
                error = winand::decode_text(failure.what());
            }
        } else if (initialized && java && (*command == L"winand/jdwpCommand" || *command == L"winand/jdwpIdSizes")) {
            try {
                if (live.StoppedThread()) throw std::runtime_error("Resume the native Windows stop before issuing JDWP commands.");
                if (*command == L"winand/jdwpIdSizes") response.emplace(L"body", Value{java->IdSizes()});
                else {
                    const auto set = request.number({L"arguments", L"commandSet"}).value_or(0);
                    const auto op = request.number({L"arguments", L"command"}).value_or(0);
                    const auto hex = request.string({L"arguments", L"payloadHex"}).value_or(L"");
                    if (!(set >= 1 && set <= 255 && op >= 1 && op <= 255 && std::floor(set) == set && std::floor(op) == op) || hex.size()%2 || hex.size()>1024*1024) throw std::runtime_error("Invalid raw JDWP command or payload");
                    if ((set == 1 && (op == 6 || op == 8 || op == 9 || op == 10)) || (set == 11 && (op == 2 || op == 3)) || set == 15) throw std::runtime_error("Use managed DAP commands for VM suspension, disposal, and event requests.");
                    std::string bytes; const auto encoded = winand::encode_text(hex, winand::Encoding::Utf8);
                    if (encoded.size() != hex.size()) throw std::runtime_error("Invalid hexadecimal payload");
                    for (size_t i = 0; i < encoded.size(); i += 2) {
                        unsigned value = 0; const auto result = std::from_chars(encoded.data()+i, encoded.data()+i+2, value, 16);
                        if (result.ec != std::errc{} || result.ptr != encoded.data()+i+2) throw std::runtime_error("Invalid hexadecimal payload");
                        bytes.push_back(static_cast<char>(value));
                    }
                    const auto reply = java->Command(static_cast<unsigned>(set), static_cast<unsigned>(op), bytes);
                    std::wstring output; const wchar_t* digits = L"0123456789abcdef";
                    for (unsigned char byte : reply) { output += digits[byte >> 4]; output += digits[byte & 15]; }
                    response.emplace(L"body", Value{Object{{L"payloadHex", Value{std::move(output)}}}});
                }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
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
        if (notify_java_pause) java_stop(paused_java_thread, L"pause", true);
        if (notify_process)
            event(L"process", {{L"name", Value{std::move(process_name)}},
                               {L"systemProcessId", Value{static_cast<double>(live.Pid())}},
                               {L"isLocalProcess", Value{true}},
                               {L"startMethod", Value{std::wstring(L"launch")}}});
        if (disconnect) return 0;
    }
}
