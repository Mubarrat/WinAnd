#include <winsock2.h>

#include "debug_session.h"
#include "dap_transport.h"
#include "diagnostic_session.h"
#include "json.h"
#include "capture_adapter.h"
#include "live_capture.h"
#include "jdwp.h"
#include "debug_values.h"
#include "thread_registry.h"
#include "value_path.h"
#include "process_inspector.h"
#include "process_profiler.h"
#include <limits>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iostream>
#include <map>
#include <set>
#include <chrono>
#include <fstream>
#include <regex>
#include <cwctype>
#include <tuple>

namespace winand::devtools {
using Object = Value::Object;

int RunDebugSession(SOCKET socket) {
    winand::devtools::LiveCapture live;
    DiagnosticSession session;
    ProcessProfiler profiler;
    std::unique_ptr<JdwpSession> java;
    bool java_suspended = false;
    bool java_initial_stop = false;
    std::unique_ptr<JdwpListener> java_listener;
    bool break_unhandled = true;
    uint32_t java_exception_request = 0;
    std::optional<JdwpEvent> java_exception;
    std::map<double, std::pair<uint64_t, unsigned>> java_objects;
    ThreadRegistry thread_registry;
    ReferenceIds references;
    std::map<uint64_t, double> java_thread_ids;
    std::map<double, uint64_t> java_threads;
    std::map<double, std::wstring> java_names;
    std::map<double, Value::Object> java_frames;

    uint32_t java_step = 0;
    std::vector<std::pair<unsigned, uint64_t>> java_holds;
    std::vector<std::filesystem::path> java_roots;
    SourcePaths source_paths;
    std::set<std::wstring> observed_java_sources;
    struct JavaBreakpoint {
        double id;
        unsigned line;
        std::wstring signature;
        std::vector<uint32_t> requests;
        std::set<std::tuple<uint64_t, uint64_t, uint64_t>> bound;
        BreakpointPolicy policy;
    };
    struct JavaSource { uint32_t prepare = 0, inner_prepare = 0; std::vector<JavaBreakpoint> points; };
    std::map<std::wstring, JavaSource> java_sources;
    struct JavaFunction { double id; std::wstring signature, name, descriptor; BreakpointPolicy policy;
        uint32_t prepare = 0; std::vector<uint32_t> requests; std::set<std::tuple<uint64_t,uint64_t,uint64_t>> bound; };
    std::vector<JavaFunction> java_functions;
    std::map<std::wstring,JdwpFieldWatch> java_data_ids;
    std::vector<std::pair<unsigned,uint32_t>> java_watches;
    const auto reset_java_bindings = [&] {
        java_data_ids.clear(); java_watches.clear();
        for (auto& point : java_functions) { point.prepare = 0; point.requests.clear(); point.bound.clear(); point.policy.hits = 0; }
    };
    double next_breakpoint_id = 2;
    bool initialized = false;
    std::optional<Value> last_launch;
    double sequence = 0;
    std::string payload;
    DapInput input(socket);
    bool write_failed = false;
    std::size_t sent_output = 0;
    bool report_exit = false;
    bool stop_on_entry = true;
    bool configuration_done = false;
    bool waiting_at_loader = false;
    struct SourceBreakpoint { double id; DWORD line; std::set<DWORD64> addresses; BreakpointPolicy policy; };
    struct FunctionBreakpoint { double id; std::wstring name; DWORD64 address = 0; BreakpointPolicy policy; };
    std::vector<FunctionBreakpoint> native_functions;
    std::map<std::wstring, std::vector<SourceBreakpoint>> native_sources;
    std::set<DWORD64> native_bound;
    std::map<double, DWORD> native_register_frames;
    std::map<double, std::pair<DWORD, unsigned>> native_local_frames;
    std::map<double, double> native_local_refs;
    std::map<double, NativeLocal> native_children;
    std::map<std::pair<DWORD,unsigned>, double> native_frame_ids;
    std::map<std::pair<DWORD,unsigned>, std::vector<NativeLocal>> native_locals_cache;
    const auto clear_native_values = [&] {
        native_children.clear(); native_locals_cache.clear();
    };
    const auto clear_native_frames = [&] {
        native_register_frames.clear(); native_local_frames.clear(); native_local_refs.clear(); native_frame_ids.clear();
        clear_native_values();
    };
    const auto native_locals = [&](DWORD thread, unsigned depth) -> const std::vector<NativeLocal>& {
        const auto key = std::pair{thread,depth};
        auto found = native_locals_cache.find(key);
        if (found == native_locals_cache.end()) found = native_locals_cache.emplace(key,live.NativeLocals(thread,depth)).first;
        return found->second;
    };
    std::map<std::wstring, NativeLocal> native_data_ids;


    const auto read_source_mappings = [](const Value& request) {
        SourcePaths mappings;
        if (const auto* map = request.lookup({L"arguments", L"sourceFileMap"})) {
            const auto* entries = std::get_if<Object>(&map->data);
            if (!entries || entries->size() > 256) throw std::runtime_error("sourceFileMap must be an object of build paths to local paths.");
            for (const auto& [from, value] : *entries) {
                const auto* to = std::get_if<std::wstring>(&value.data);
                if (!to || from.empty() || to->empty() || from.find(L'\0') != from.npos || to->find(L'\0') != to->npos || !std::filesystem::path(*to).is_absolute())
                    throw std::runtime_error("Invalid sourceFileMap entry.");
                mappings.Add(from, *to);
            }
        }
        if (const auto* value = request.lookup({L"arguments", L"sourcePaths"})) {
            const auto* roots = std::get_if<Value::Array>(&value->data);
            if (!roots || roots->size() > 64) throw std::runtime_error("sourcePaths must be an array of up to 64 directories.");
            for (const auto& root : *roots) {
                const auto* path = std::get_if<std::wstring>(&root.data);
                if (!path || path->find(L'\0') != path->npos || !std::filesystem::path(*path).is_absolute())
                    throw std::runtime_error("Invalid source root.");
                mappings.AddRoot(*path);
            }
        }
        return mappings;
    };
    const auto event = [&](std::wstring name, Object body = {}) {
        write_failed |= !WriteFrame(socket, {{L"seq", Value{++sequence}}, {L"type", Value{std::wstring(L"event")}},
                    {L"event", Value{std::move(name)}}, {L"body", Value{std::move(body)}}});
    };
    const auto policy_for = [](const Value& point) {
        BreakpointPolicy policy;
        policy.condition = point.string({L"condition"}).value_or(L"");
        policy.hit_condition = point.string({L"hitCondition"}).value_or(L"");
        policy.log_message = point.string({L"logMessage"}).value_or(L"");
        policy.logpoint = point.string({L"logMessage"}).has_value();
        return policy;
    };
    const auto emit_decision = [&](const BreakpointPolicy::Decision& decision) {
        if (decision.output) event(L"output", {{L"category", Value{std::wstring(decision.stop ? L"stderr" : L"console")}},
            {L"output", Value{*decision.output + L"\n"}}});
    };
    const auto bind_source = [&](bool notify = true, bool refresh = false) {
        if (!live.StoppedThread()) return;
        std::set<DWORD64> wanted;
        for (auto& [path, points] : native_sources) for (auto& point : points) {
            const bool previous = !point.addresses.empty();
            std::erase_if(point.addresses, [&](auto address) { return !live.HasSourceBreakpoint(address); });
            if (point.addresses.empty() || refresh) {
                for (auto address : live.ResolveSourceLines(path, point.line)) {
                    if (live.HasSourceBreakpoint(address) || live.SetSourceBreakpoint(address, true)) point.addresses.insert(address);
                }
            }
            wanted.insert(point.addresses.begin(), point.addresses.end());
            if (notify && previous != !point.addresses.empty()) event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}},
                {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{!point.addresses.empty()}}, {L"line", Value{double(point.line)}}}}}});
        }
        for (auto& point : native_functions) {
            const auto previous = point.address;
            if (point.address && !live.HasSourceBreakpoint(point.address)) point.address = 0;
            if (!point.address) {
                const auto address = live.ResolveFunction(point.name);
                if (address && live.SetSourceBreakpoint(*address, true)) point.address = *address;
            }
            if (point.address) wanted.insert(point.address);
            if (notify && previous != point.address) event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}},
                {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{point.address != 0}}}}}});
        }
        for (auto address : native_bound) if (!wanted.count(address) && !live.SetSourceBreakpoint(address, false)) wanted.insert(address);
        native_bound = std::move(wanted);
    };
    const auto java_id = [&](uint64_t raw) {
        const auto old = java_thread_ids.find(raw);
        if (old != java_thread_ids.end()) return old->second;
        const auto id = thread_registry.Register(DebugBackend::Java, raw);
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
            thread_registry.Remove(DebugBackend::Java,java_threads.at(it->first));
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
                auto reference = references.Allocate();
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
    const auto native_variables = [&](const std::vector<NativeLocal>& values, bool root = false) {
        Value::Array variables;
        for (const auto& local : values) {
            double reference = 0;
            if (local.expandable && native_children.size() < 100000) {
                reference = references.Allocate(); native_children.emplace(reference, local);
            }
            Object value{{L"name", Value{local.name}}, {L"value", Value{local.value}}, {L"variablesReference", Value{reference}}};
            if (root && ParseValuePath(local.name) && !local.name.empty()) value.emplace(L"evaluateName", Value{local.name});
            if (local.address) value.emplace(L"memoryReference", Value{HexAddress(local.address)});
            if (!local.type_name.empty()) value.emplace(L"type", Value{local.type_name});
            if (!local.unavailable_reason.empty()) value[L"value"] = Value{L"<unavailable: " + local.unavailable_reason + L">"};
            variables.emplace_back(std::move(value));
        }
        return variables;
    };
    const auto java_local_values = [&](const Value& frame) {
        const auto id = [&](const wchar_t* key) { return JdwpSession::ParseId(frame.string({key}).value_or(L"")); };
        return java->Locals(id(L"threadId"), id(L"id"), id(L"typeId"), id(L"methodId"), id(L"codeIndex"));
    };
    const auto java_lookup = [](const Value::Array& locals, std::wstring_view name) -> std::optional<std::wstring> {
        for (const auto& local : locals) if (local.string({L"name"}).value_or(L"") == name) return local.string({L"value"});
        return {};
    };
    const auto native_expression = [&](const std::vector<NativeLocal>& locals, std::wstring_view expression) -> std::optional<NativeLocal> {
        const auto path = ParseValuePath(expression);
        if (!path) return {};
        const auto root = std::find_if(locals.begin(), locals.end(), [&](const auto& local) { return local.name == path->root; });
        if (root == locals.end()) return {};
        auto current = *root;
        for (const auto& step : path->steps) {
            if (!current.expandable || !current.unavailable_reason.empty()) return {};
            using Kind = ValuePathStep::Kind;
            if (step.kind == Kind::Index) {
                const auto children = live.NativeChildren(current, step.index, 1);
                const auto name = L"[" + std::to_wstring(step.index) + L"]";
                if (children.size() != 1 || children.front().name != name) return {};
                current = children.front();
            } else {
                const auto children = live.NativeChildren(current, 0, 1000);
                const auto name = step.kind == Kind::Dereference ? L"*" : step.name;
                const auto found = std::find_if(children.begin(), children.end(), [&](const auto& item) { return item.name == name; });
                if (found == children.end() || std::count_if(children.begin(), children.end(), [&](const auto& item) { return item.name == name; }) != 1) return {};
                current = *found;
            }
        }
        return current;
    };
    const auto native_lookup = [&](const std::vector<NativeLocal>& locals, std::wstring_view name) -> std::optional<std::wstring> {
        const auto local = native_expression(locals, name);
        if (!local || local->value == L"<unavailable>" || !local->unavailable_reason.empty()) return {};
        return local->value;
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
    const auto bind_java_functions = [&](const std::wstring& prepared = L"", bool notify = true) {
        if (!java || live.StoppedThread()) return;
        for (auto& point : java_functions) {
            if (!prepared.empty() && prepared != point.signature) continue;
            const bool previous = !point.requests.empty();
            try {
                auto pattern = point.signature.substr(1, point.signature.size()-2);
                std::replace(pattern.begin(),pattern.end(),L'/',L'.');
                if (!point.prepare) point.prepare = java->ClassPrepare(pattern);
                for (const auto& location : java->ResolveMethod(point.signature,point.name,point.descriptor)) {
                    const auto key = std::make_tuple(location.type,location.method,location.index);
                    if (point.bound.count(key)) continue;
                    point.requests.push_back(java->Breakpoint(location)); point.bound.insert(key);
                }
            } catch (const std::exception& failure) {
                event(L"output", {{L"category",Value{std::wstring(L"stderr")}}, {L"output",Value{L"Java function breakpoint: " + winand::decode_text(failure.what()) + L"\n"}}});
            }
            if (notify && previous != !point.requests.empty()) event(L"breakpoint", {{L"reason",Value{std::wstring(L"changed")}},
                {L"breakpoint",Value{Object{{L"id",Value{point.id}},{L"verified",Value{!point.requests.empty()}}}}}});
        }
    };
    const auto bind_all_java = [&] {
        bind_java_functions();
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
                if (e.kind == 2) {
                    bool known = false, stop = false;
                    std::optional<Value::Array> locals;
                    const auto lookup = [&](std::wstring_view name) -> std::optional<std::wstring> {
                        if (!locals) {
                            try {
                                auto stack = java->Stack(JdwpSession::FormatId(e.thread));
                                locals = stack.empty() ? Value::Array{} : java_local_values(stack.front());
                            } catch (const std::exception&) { locals = Value::Array{}; }
                        }
                        return java_lookup(*locals, name);
                    };
                    for (auto& [path, source] : java_sources) for (auto& point : source.points) {
                        if (std::find(point.requests.begin(), point.requests.end(), e.request) == point.requests.end()) continue;
                        known = true;
                        const auto decision = point.policy.Hit(lookup); emit_decision(decision); stop |= decision.stop;
                    }
                    for (auto& point : java_functions) {
                        if (std::find(point.requests.begin(),point.requests.end(),e.request) == point.requests.end()) continue;
                        known = true; const auto decision = point.policy.Hit(lookup); emit_decision(decision); stop |= decision.stop;
                    }
                    if (!known || stop) { reason = L"breakpoint"; thread = e.thread; }
                }
                if (e.kind == 4 && e.request == java_exception_request && !e.catch_location.type) { exception = e; }
                if ((e.kind == 20 || e.kind == 21) && std::find(java_watches.begin(),java_watches.end(),std::make_pair(e.kind,e.request)) != java_watches.end()) {
                    reason = L"data breakpoint"; thread = e.thread;
                }
                if (e.kind == 8) {
                    bind_java_functions(e.signature);
                    for (auto& [path, source] : java_sources) {
                        try { bind_java(source, e.signature); } catch (const std::exception& failure) { report_java_error(failure); }
                        for (const auto& point : source.points) if (!point.requests.empty())
                            event(L"breakpoint", {{L"reason", Value{std::wstring(L"changed")}}, {L"breakpoint", Value{Object{{L"id", Value{point.id}}, {L"verified", Value{true}}, {L"line", Value{double(point.line)}}}}}});
                    }
                }
            }
            if (exception) { reason = L"exception"; thread = exception->thread; }
            if (death) { java.reset(); reset_java_bindings(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); thread_registry.Clear(DebugBackend::Java); observed_java_sources.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0; return; }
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
            java.reset(); reset_java_bindings(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); thread_registry.Clear(DebugBackend::Java); observed_java_sources.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0;
        }
    };
    for (;;) {
        if (report_exit) {
            try {
            if (const auto stopped = live.PollDebugStop(!native_sources.empty() || !native_functions.empty() || !native_bound.empty())) {
                clear_native_frames();
                const auto software_hit = live.IsSoftwareBreakpointStop();
                const auto hit_address = software_hit ? live.NativeRegisters().Rip : 0;
                bind_source(true, stopped->dwDebugEventCode == LOAD_DLL_DEBUG_EVENT);
                bool skip_breakpoint = false;
                if (software_hit) {
                    bool known = false, stop = false;
                    std::optional<std::vector<NativeLocal>> locals;
                    const auto lookup = [&](std::wstring_view name) -> std::optional<std::wstring> {
                        if (!locals) { try { locals = native_locals(live.StoppedThread(), 0); } catch (const std::exception&) { locals = std::vector<NativeLocal>{}; } }
                        return native_lookup(*locals, name);
                    };
                    const auto hit = [&](auto& point) {
                        if constexpr (requires { point.addresses; }) { if (!point.addresses.count(hit_address)) return; }
                        else if (point.address != hit_address) return;
                        known = true; const auto decision = point.policy.Hit(lookup); emit_decision(decision); stop |= decision.stop;
                    };
                    for (auto& [path, points] : native_sources) for (auto& point : points) hit(point);
                    for (auto& point : native_functions) hit(point);
                    skip_breakpoint = known && !stop;
                }
                if (skip_breakpoint) {
                    if (!live.ContinueFilteredBreakpoint()) throw std::runtime_error("Could not continue filtered breakpoint.");
                } else if ((stopped->dwDebugEventCode == LOAD_DLL_DEBUG_EVENT || stopped->dwDebugEventCode == OUTPUT_DEBUG_STRING_EVENT)) {
                    if (!live.ContinueDebugStop()) return 1;
                } else if (!stop_on_entry && !live.IsBreakpointStop() && !live.IsExceptionStop() && !live.IsPauseStop() &&
                           stopped->u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT) {
                    if (configuration_done) {
                        if (!live.ContinueDebugStop()) return 1;
                    } else {
                        waiting_at_loader = true;
                    }
                } else {
                if (software_hit) live.DiscardStep();
                event(L"stopped", {{L"reason", Value{std::wstring(live.IsExceptionStop() ? L"exception" : live.IsPauseStop() ? L"pause" : live.IsDataBreakpointStop() ? L"data breakpoint" : live.IsBreakpointStop() ? L"breakpoint" : live.IsStepStop() ? L"step" : L"entry")}},
                                   {L"threadId", Value{thread_registry.Register(DebugBackend::Native,live.StoppedThread())}},
                                   {L"allThreadsStopped", Value{true}}});
                }
            }
            } catch (const std::exception& failure) {
                event(L"output", {{L"category", Value{std::wstring(L"stderr")}}, {L"output", Value{L"Native debugger: " + winand::decode_text(failure.what()) + L"\n"}}});
                if (live.StoppedThread()) event(L"stopped", {{L"reason", Value{std::wstring(L"exception")}}, {L"threadId", Value{thread_registry.Register(DebugBackend::Native,live.StoppedThread())}}, {L"allThreadsStopped", Value{true}}});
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
                java_listener.reset(); java.reset(); reset_java_bindings(); java_holds.clear(); java_suspended = false; java_initial_stop = false; java_names.clear(); java_threads.clear(); java_thread_ids.clear(); thread_registry.Clear(DebugBackend::Java); observed_java_sources.clear(); java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0;
            }
        }

        profiler.Tick(live.StoppedThread() != 0);
        thread_registry.Refresh(DebugBackend::Native,live.NativeThreads());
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
        if (request.string({L"type"}) != L"request" || !command || !seq || !(*seq >= 1 && *seq <= 2147483647 && std::floor(*seq) == *seq)) return 1;

        Object response{{L"type", Value{std::wstring(L"response")}},
            {L"request_seq", Value{*seq}}, {L"command", Value{*command}}};
        std::wstring error;
        bool notify_initialized = false;
        bool notify_process = false;
        std::wstring process_name;
        bool notify_attach = false;
        const bool disconnect = *command == L"disconnect";
        const auto requested_dap_thread = request.number({L"arguments", L"threadId"}).value_or(0);
        const auto target_thread = thread_registry.Lookup(requested_dap_thread);
        const auto requested_thread = target_thread && target_thread->backend == DebugBackend::Native ? static_cast<double>(target_thread->id) : 0;
        const auto java_thread = java_threads.find(requested_dap_thread);
        const auto java_frame_id = request.number({L"arguments", L"frameId"}).value_or(0);
        bool notify_java_pause = false;
        uint64_t paused_java_thread = 0;
        if (requested_dap_thread && !target_thread) {
            error = L"Unknown or expired DAP thread ID.";
        } else if (*command == L"initialize" && !initialized) {
            initialized = true;
            notify_initialized = true;
            response.emplace(L"body", Value{Object{{L"supportsConfigurationDoneRequest", Value{true}}, {L"supportsSteppingGranularity", Value{true}}, {L"supportsInstructionBreakpoints", Value{true}}, {L"supportsDisassembleRequest", Value{true}}, {L"supportsTerminateRequest", Value{true}}, {L"supportsRestartRequest", Value{true}}, {L"supportsExceptionInfoRequest", Value{true}}, {L"supportsReadMemoryRequest", Value{true}}, {L"supportsWriteMemoryRequest", Value{true}}, {L"supportsSetVariable", Value{true}}, {L"supportsDataBreakpoints", Value{true}}, {L"supportsSetExpression", Value{true}}, {L"supportsModulesRequest", Value{true}}, {L"supportsLoadedSourcesRequest", Value{true}}, {L"supportsFunctionBreakpoints", Value{true}}, {L"supportsConditionalBreakpoints", Value{true}}, {L"supportsHitConditionalBreakpoints", Value{true}}, {L"supportsLogPoints", Value{true}}, {L"exceptionBreakpointFilters", Value{Value::Array{Value{Object{{L"filter", Value{std::wstring(L"uncaught")}}, {L"label", Value{std::wstring(L"Uncaught Exceptions (Native and Java)")}}, {L"default", Value{true}}}}}}}}});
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
                } else if (auto info = live.ExceptionInfo(); info && (!requested_dap_thread || (target_thread && target_thread->backend == DebugBackend::Native && requested_thread == live.StoppedThread()))) {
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
            if (live.Running() && !live.OwnsLaunch()) {
                if (!disconnect) error = L"Cannot terminate an attached process; disconnect to detach.";
                else if (!live.Detach()) error = L"Could not safely detach; process remains under debugger control.";
            } else if (!(disconnect && live.OwnsLaunch() ? live.EndForRestart() : live.StopOwnedLaunch()))
                error = L"Could not stop the executable launched by WinAnd.";
            java_listener.reset();
            if (java && !live.StoppedThread()) {
                try { java->Dispose(); } catch (const std::exception&) {}
            }
            java.reset(); reset_java_bindings(); java_suspended = false; java_holds.clear(); java_exception_request = 0; java_exception.reset(); java_objects.clear(); java_frames.clear(); java_names.clear(); java_threads.clear(); java_thread_ids.clear(); thread_registry.Clear(DebugBackend::Java); observed_java_sources.clear();
        } else if (initialized && *command == L"threads") {
            Value::Array threads;
            for (auto id : live.NativeThreads()) threads.emplace_back(Object{{L"id", Value{thread_registry.Register(DebugBackend::Native,id)}}, {L"name", Value{L"Native thread " + std::to_wstring(id)}}});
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
                        const auto id = references.Allocate();
                        java_frames.emplace(id, frame);
                        frame[L"id"] = Value{id}; frame[L"column"] = Value{1.0};
                        if (const auto path = stack[i].string({L"source", L"path"})) {
                            std::set<std::wstring> matches;
                            if (auto mapped = source_paths.Existing(*path)) matches.insert(*mapped);
                            const auto relative = std::filesystem::path(*path);
                            if (!relative.is_absolute() && !relative.has_root_name()) for (const auto& root : java_roots) {
                                if (auto mapped = source_paths.Existing((root / relative).wstring())) matches.insert(*mapped);
                            }
                            frame.erase(L"source");
                            if (matches.size() == 1) {
                                const auto& candidate = *matches.begin();
                                frame[L"source"] = Value{Object{{L"name", Value{std::filesystem::path(candidate).filename().wstring()}}, {L"path", Value{candidate}}}};
                                if (observed_java_sources.size() < 4096) observed_java_sources.insert(candidate);
                            } else { frame[L"line"] = Value{0.0}; frame[L"column"] = Value{0.0}; }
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
        } else if (initialized && *command == L"pause") {
            try {
                if (!(requested_thread >= 0 && requested_thread <= MAXDWORD && std::floor(requested_thread) == requested_thread)) throw std::runtime_error("Invalid native thread ID.");
                if (live.StoppedThread()) throw std::runtime_error("Native process is already stopped.");
                if (!live.Pause(static_cast<DWORD>(requested_thread))) throw std::runtime_error("Could not request a native pause.");
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && (*command == L"readMemory" || *command == L"writeMemory")) {
            try {
                const auto base = ParseAddress(request.string({L"arguments", L"memoryReference"}).value_or(L""));
                const auto address = base ? OffsetAddress(*base, request.number({L"arguments", L"offset"}).value_or(0)) : std::nullopt;
                if (!address) throw std::runtime_error("Invalid native memory reference or offset.");
                if (*command == L"readMemory") {
                    const auto count = request.number({L"arguments", L"count"}).value_or(-1);
                    if (!(count >= 0 && count <= 65536 && std::floor(count) == count)) throw std::runtime_error("Invalid memory read count.");
                    const auto bytes = live.ReadMemory(*address, static_cast<size_t>(count));
                    response.emplace(L"body", Value{Object{{L"address", Value{HexAddress(*address)}}, {L"data", Value{EncodeBase64(bytes)}},
                        {L"unreadableBytes", Value{count - double(bytes.size())}}}});
                } else {
                    const auto data = request.string({L"arguments", L"data"});
                    const auto bytes = data ? DecodeBase64(*data,65536) : std::nullopt;
                    if (!bytes) throw std::runtime_error("Invalid Base64 memory data or size.");
                    const auto written = live.WriteMemory(*address,*bytes,request.boolean({L"arguments", L"allowPartial"}).value_or(false));
                    clear_native_values();
                    response.emplace(L"body", Value{Object{{L"bytesWritten", Value{double(written)}}, {L"offset", Value{0.0}}}});
                }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && (*command == L"winand/profileStart" || *command == L"winand/profileRead" || *command == L"winand/profileStop")) {
            try {
                if (*command == L"winand/profileStart") {
                    const auto interval = request.number({L"arguments", L"intervalMs"}).value_or(500);
                    if (!live.Running() || !(interval >= 100 && interval <= 60000 && std::floor(interval) == interval))
                        throw std::runtime_error("Start a process and choose a 100 to 60000 ms interval.");
                    profiler.Start(live.Pid(), static_cast<unsigned>(interval), request.boolean({L"arguments", L"sampleInstructionPointers"}).value_or(false));
                    profiler.Tick(live.StoppedThread() != 0);
                } else if (*command == L"winand/profileStop") profiler.Stop();
                const auto offset = request.number({L"arguments", L"offset"}).value_or(0), count = request.number({L"arguments", L"count"}).value_or(16);
                if (!(offset >= 0 && offset <= 100000000 && std::floor(offset) == offset && count >= 1 && count <= 16 && std::floor(count) == count))
                    throw std::runtime_error("Invalid profile sample page.");
                response.emplace(L"body", Value{profiler.Read(static_cast<size_t>(offset), static_cast<size_t>(count))});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && (*command == L"winand/inspectProcess" || *command == L"winand/inspectWindows" || *command == L"winand/inspectVfs" || *command == L"winand/inspectApp" || *command == L"winand/inspectVfsDirectory")) {
            try {
                if (!live.Running()) throw std::runtime_error("No running inspection target.");
                ProcessInspector inspector(live.Pid());
                if (*command == L"winand/inspectVfs") response.emplace(L"body", Value{inspector.Vfs()});
                else if (*command == L"winand/inspectVfsDirectory") {
                    const auto offset = request.number({L"arguments", L"offset"}).value_or(0), count = request.number({L"arguments", L"count"}).value_or(100);
                    if (!(offset >= 0 && offset <= 1000000 && std::floor(offset) == offset && count >= 1 && count <= 256 && std::floor(count) == count))
                        throw std::runtime_error("Invalid directory page.");
                    response.emplace(L"body", Value{inspector.VfsDirectory(request.string({L"arguments", L"guest"}).value_or(L""), static_cast<size_t>(offset), static_cast<size_t>(count))});
                }
                else if (*command == L"winand/inspectProcess") response.emplace(L"body", Value{inspector.Metrics()});
                else if (*command == L"winand/inspectWindows") response.emplace(L"body", Value{Object{{L"windows", Value{inspector.Windows()}}}});
                else {
                    auto app = inspector.Application();
                    // A running process may not be a packaged app. Report this separately.
                    const Value metadata{app};
                    if (const auto path = metadata.string({L"executable"}); path && !path->empty()) {
                        try { app.emplace(L"package", Value{InspectPackage(*path)}); }
                        catch (const std::exception& failure) { app.emplace(L"packageError", Value{winand::decode_text(failure.what())}); }
                    }
                    response.emplace(L"body", Value{std::move(app)});
                }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"winand/symbols") {
            try {
                const auto base = ParseAddress(request.string({L"arguments", L"module"}).value_or(L""));
                const auto offset = request.number({L"arguments", L"offset"}).value_or(0), count = request.number({L"arguments", L"count"}).value_or(64);
                if (!base || !(offset >= 0 && offset <= 1000000 && std::floor(offset) == offset && count >= 1 && count <= 128 && std::floor(count) == count))
                    throw std::runtime_error("Supply a loaded module base and a valid symbol page.");
                const auto page = live.NativeSymbols(*base, request.string({L"arguments", L"filter"}).value_or(L""), static_cast<size_t>(offset), static_cast<size_t>(count));
                Value::Array symbols;
                for (const auto& symbol : page.symbols) symbols.emplace_back(Object{{L"name", Value{symbol.name}}, {L"address", Value{HexAddress(symbol.address)}},
                    {L"size", Value{double(symbol.size)}}, {L"flags", Value{double(symbol.flags)}}});
                response.emplace(L"body", Value{Object{{L"symbols", Value{std::move(symbols)}}, {L"hasMore", Value{page.more}}, {L"nextOffset", Value{offset+double(page.symbols.size())}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"modules") {
            const auto start = request.number({L"arguments", L"startModule"}).value_or(0), count = request.number({L"arguments", L"moduleCount"}).value_or(0);
            if (!(start >= 0 && start <= 100000 && std::floor(start) == start && count >= 0 && count <= 100000 && std::floor(count) == count)) error = L"Invalid module range.";
            else {
                Value::Array modules;
                const auto loaded = live.NativeModules();
                for (size_t i = static_cast<size_t>(start); i < loaded.size() && (!count || modules.size() < count) && modules.size() < 4096; ++i) {
                    const auto& module = loaded[i];
                    Object entry{{L"id", Value{HexAddress(module.base)}}, {L"name", Value{module.path.empty() ? HexAddress(module.base) : std::filesystem::path(module.path).filename().wstring()}},
                        {L"path", Value{module.path}}, {L"symbolStatus", Value{module.symbols}}, {L"symbolFilePath", Value{module.pdb}},
                        {L"addressRange", Value{HexAddress(module.base) + L" - " + HexAddress(module.base + module.size)}}};
                    modules.emplace_back(std::move(entry));
                }
                response.emplace(L"body", Value{Object{{L"modules", Value{std::move(modules)}}, {L"totalModules", Value{double(loaded.size())}}}});
            }
        } else if (initialized && *command == L"loadedSources") {
            try {
                auto paths = live.NativeLoadedSources();
                std::set<std::wstring> unique(paths.begin(),paths.end());
                unique.insert(observed_java_sources.begin(),observed_java_sources.end());
                Value::Array sources;
                for (const auto& path : unique) {
                    if (sources.size() >= 4096) break;
                    sources.emplace_back(Object{{L"name", Value{std::filesystem::path(path).filename().wstring()}}, {L"path", Value{path}}});
                }
                response.emplace(L"body",Value{Object{{L"sources",Value{std::move(sources)}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"dataBreakpointInfo") {
            try {
                Object info{{L"dataId", Value{nullptr}}, {L"description", Value{std::wstring(L"Only aligned 1/2/4/8-byte native memory-backed variables can be watched.")}}, {L"canPersist", Value{false}}};
                const auto requested_ref = request.number({L"arguments",L"variablesReference"}).value_or(0);
                if (java && java_suspended && !live.StoppedThread() && java_objects.count(requested_ref)) {
                    const auto name = request.string({L"arguments",L"name"}).value_or(L"");
                    const auto [object, tag] = java_objects.at(requested_ref);
                    if (tag != '[' && java_data_ids.size() < 4096) if (auto field = java->FindFieldWatch(object,name)) {
                        const auto key = L"java-data-" + std::to_wstring(static_cast<uint32_t>(references.Allocate()));
                        java_data_ids.emplace(key,*field); info[L"dataId"] = Value{key};
                        info[L"description"] = Value{name + L" (Java instance field)"};
                        Value::Array access;
                        if (field->read) access.emplace_back(std::wstring(L"read"));
                        if (field->write) access.emplace_back(std::wstring(L"write"));
                        if (field->read && field->write) access.emplace_back(std::wstring(L"readWrite"));
                        info[L"accessTypes"] = Value{std::move(access)};
                    }
                } else if (live.StoppedThread()) {
                    const auto name = request.string({L"arguments",L"name"}).value_or(L"");
                    auto reference = request.number({L"arguments",L"variablesReference"}).value_or(0);
                    if (!reference && native_local_refs.count(java_frame_id)) reference = native_local_refs.at(java_frame_id);
                    std::vector<NativeLocal> locals;
                    if (native_local_frames.count(reference)) {
                        const auto [thread,depth] = native_local_frames.at(reference); locals = native_locals(thread,depth);
                    } else if (native_children.count(reference)) locals = live.NativeChildren(native_children.at(reference),0,1000);
                    const NativeLocal* selected = nullptr;
                    for (const auto& local : locals) if (local.name == name) { if (selected) { selected = nullptr; break; } selected = &local; }
                    if (selected && selected->address && selected->thread && (selected->byte_size == 1 || selected->byte_size == 2 || selected->byte_size == 4 || selected->byte_size == 8) && selected->address % selected->byte_size == 0 && native_data_ids.size() < 4096) {
                        const auto key = L"native-data-" + std::to_wstring(static_cast<uint32_t>(references.Allocate()));
                        native_data_ids.emplace(key,*selected);
                        info[L"dataId"] = Value{key}; info[L"description"] = Value{name + L" at " + HexAddress(selected->address) + L" (native thread-local hardware watchpoint)"};
                        info[L"accessTypes"] = Value{Value::Array{Value{std::wstring(L"write")},Value{std::wstring(L"readWrite")}}};
                    }
                }
                response.emplace(L"body",Value{std::move(info)});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"setDataBreakpoints") {
            try {
                const auto* raw = request.lookup({L"arguments",L"breakpoints"});
                const auto* points = raw ? std::get_if<Value::Array>(&raw->data) : nullptr;
                if (!points || points->size() > 1024) throw std::runtime_error("Supply up to 1024 data breakpoints.");
                if (java && java_suspended && !live.StoppedThread()) {
                    for (const auto& [kind,id] : java_watches) java->Clear(kind,id);
                    java_watches.clear(); Value::Array results;
                    for (const auto& point : *points) {
                        const auto id = point.string({L"dataId"}).value_or(L"");
                        const auto mode = point.string({L"accessType"}).value_or(L"write");
                        const auto field = java_data_ids.find(id);
                        bool ok = false; std::wstring message = L"Unsupported or expired Java field watchpoint";
                        std::vector<std::pair<unsigned,uint32_t>> installed;
                        if (field != java_data_ids.end() && !point.string({L"condition"}) && !point.string({L"hitCondition"}) &&
                            (mode == L"read" || mode == L"write" || mode == L"readWrite")) {
                            try {
                                if (mode != L"write") installed.emplace_back(20,java->WatchField(field->second,false));
                                if (mode != L"read") installed.emplace_back(21,java->WatchField(field->second,true));
                                java_watches.insert(java_watches.end(),installed.begin(),installed.end()); ok = true; message = L"Java instance field watchpoint installed";
                            } catch (const std::exception& failure) {
                                for (const auto& [kind,request] : installed) try { java->Clear(kind,request); } catch (...) {}
                                message = winand::decode_text(failure.what());
                            }
                        }
                        results.emplace_back(Object{{L"verified",Value{ok}},{L"message",Value{message}}});
                    }
                    response.emplace(L"body",Value{Object{{L"breakpoints",Value{std::move(results)}}}});
                } else {
                if (!live.StoppedThread()) throw std::runtime_error("Set data breakpoints while the relevant backend is stopped.");
                std::vector<NativeDataBreakpoint> watches;
                std::vector<bool> valid;
                DWORD thread = 0;
                for (const auto& point : *points) {
                    const auto id = point.string({L"dataId"}).value_or(L""); const auto it = native_data_ids.find(id);
                    const auto mode = point.string({L"accessType"}).value_or(L"write");
                    if (it == native_data_ids.end() || watches.size() >= 2 || (mode != L"write" && mode != L"readWrite") || point.string({L"condition"}) || point.string({L"hitCondition"}) || (thread && thread != it->second.thread)) { valid.push_back(false); continue; }
                    const auto& local = it->second;
                    thread = local.thread; watches.push_back({local.address,static_cast<unsigned>(local.byte_size),mode == L"readWrite"}); valid.push_back(true);
                }
                const bool installed = live.SetDataBreakpoints(thread,watches);
                Value::Array results;
                for (bool okay : valid) results.emplace_back(Object{{L"verified",Value{installed && okay}}, {L"message",Value{std::wstring(installed && okay ? L"Native hardware watchpoint installed" : L"Watchpoint unavailable (two slots on one native thread; no conditions)")}}});
                if (points->empty() && !installed) throw std::runtime_error("Could not clear hardware data breakpoints.");
                response.emplace(L"body",Value{Object{{L"breakpoints",Value{std::move(results)}}}});
                }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"setFunctionBreakpoints") {
            try {
                const auto* value = request.lookup({L"arguments", L"breakpoints"});
                const auto* points = value ? std::get_if<Value::Array>(&value->data) : nullptr;
                if (!points || points->size() > 1024) throw std::runtime_error("Supply up to 1024 native function breakpoints.");
                // Cannot safely send JDWP requests during a Win32 debug event.
                // Reject changes rather than leave old Java breakpoints armed invisibly.
                if (java && live.StoppedThread() && (!java_functions.empty() || std::any_of(points->begin(),points->end(),[](const Value& p) { return p.string({L"name"}).value_or(L"").starts_with(L"java:"); })))
                    throw std::runtime_error("Resume the native stop before replacing Java function breakpoints.");
                if (java) for (const auto& point : java_functions) {
                    if (point.prepare) java->Clear(8,point.prepare);
                    for (auto id : point.requests) java->Clear(2,id);
                }
                native_functions.clear(); java_functions.clear();
                std::vector<std::pair<bool,size_t>> order;
                for (const auto& point : *points) {
                    const auto name = point.string({L"name"}).value_or(L""); auto policy = policy_for(point);
                    if (name.empty() || name.size() > 1024 || name.find(L'\0') != name.npos || !policy.Valid()) { order.emplace_back(false,SIZE_MAX); continue; }
                    if (name.starts_with(L"java:")) {
                        const auto end = name.find(L'(',5);
                        const auto dot = name.rfind(L'.',end == name.npos ? name.size() : end);
                        if (dot == name.npos || dot <= 5 || dot + 1 >= (end == name.npos ? name.size() : end)) { order.emplace_back(false,SIZE_MAX); continue; }
                        auto type = name.substr(5,dot-5); std::replace(type.begin(),type.end(),L'.',L'/');
                        order.emplace_back(true,java_functions.size());
                        java_functions.push_back({next_breakpoint_id++,L"L"+type+L";",name.substr(dot+1,end == name.npos ? name.npos : end-dot-1),end == name.npos ? L"" : name.substr(end),std::move(policy)});
                    } else { order.emplace_back(false,native_functions.size()); native_functions.push_back({next_breakpoint_id++, name, 0, std::move(policy)}); }
                }
                bind_source(false); bind_java_functions(L"",false);
                Value::Array breaks;
                for (auto [managed,i] : order) {
                    if (i == SIZE_MAX) breaks.emplace_back(Object{{L"verified", Value{false}}, {L"message", Value{std::wstring(L"Invalid function name or hit condition.")}}});
                    else if (managed) { const auto& point = java_functions[i]; breaks.emplace_back(Object{{L"id",Value{point.id}},{L"verified",Value{!point.requests.empty()}},{L"message",Value{std::wstring(point.requests.empty() ? L"Waiting for Java class/method" : L"Java method resolved")}}}); }
                    else { const auto& point = native_functions[i]; breaks.emplace_back(Object{{L"id", Value{point.id}}, {L"verified", Value{point.address != 0}}, {L"message", Value{std::wstring(point.address ? L"Native function resolved" : L"Waiting for a matching native symbol")}}}); }
                }
                response.emplace(L"body", Value{Object{{L"breakpoints", Value{std::move(breaks)}}}});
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
                        if (!(line >= 1 && line <= MAXDWORD && std::floor(line) == line) || !policy_for(point).Valid()) { order.push_back(0); continue; }
                        const auto id = next_breakpoint_id++;
                        target.points.push_back(JavaBreakpoint{id, static_cast<unsigned>(line), java_signature(*source), {}, {}, policy_for(point)});
                        order.push_back(id);
                    }
                    if (java) bind_java(target);
                    for (size_t i = 0, valid = 0; i < order.size(); ++i) {
                        if (!order[i]) breaks.emplace_back(Object{{L"verified", Value{false}}, {L"line", Value{(*points)[i].number({L"line"}).value_or(0)}}, {L"message", Value{std::wstring(L"Invalid source line or hit condition.")}}});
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
                        if (!(line >= 1 && line <= MAXDWORD && std::floor(line) == line) || !policy_for(point).Valid()) { order.push_back(0); continue; }
                        auto found = std::find_if(old.begin(), old.end(), [&](const auto& p) { return p.line == line; });
                        auto next = found == old.end() ? SourceBreakpoint{next_breakpoint_id++, static_cast<DWORD>(line)} : *found;
                        next.addresses.clear(); // Revalidate a previously bound line after an explicit source-breakpoint update.
                        next.policy = policy_for(point); target.push_back(next); order.push_back(next.id);
                    }
                    bind_source(false);
                    Value::Array breaks;
                    for (size_t i = 0, valid = 0; i < order.size(); ++i) {
                        if (!order[i]) breaks.emplace_back(Object{{L"verified", Value{false}}, {L"line", Value{(*points)[i].number({L"line"}).value_or(0)}}, {L"message", Value{std::wstring(L"Invalid source line or hit condition.")}}});
                        else {
                            const auto& point = target[valid++];
                            Object result{{L"id", Value{point.id}}, {L"line", Value{double(point.line)}}, {L"verified", Value{!point.addresses.empty()}}};
                            if (point.addresses.empty()) result.emplace(L"message", Value{std::wstring(L"Requires a matching PDB, matching source contents and an executable line.")});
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
                auto variables = native_variables(native_locals(thread, depth), true);
                response.emplace(L"body", Value{Object{{L"variables", Value{std::move(variables)}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && live.StoppedThread() && *command == L"variables" && native_children.count(request.number({L"arguments", L"variablesReference"}).value_or(0))) {
            try {
                const auto variable = native_children.at(request.number({L"arguments", L"variablesReference"}).value());
                const auto start = request.number({L"arguments", L"start"}).value_or(0), count = request.number({L"arguments", L"count"}).value_or(100);
                if (!(start >= 0 && start <= 2147483647 && std::floor(start) == start && count >= 0 && count <= 1000 && std::floor(count) == count)) throw std::runtime_error("Invalid variable range.");
                auto variables = native_variables(live.NativeChildren(variable,static_cast<size_t>(start),static_cast<size_t>(count ? count : 100)));
                response.emplace(L"body", Value{Object{{L"variables", Value{std::move(variables)}}}});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && (*command == L"setVariable" || *command == L"setExpression")) {
            try {
                const auto reference = *command == L"setExpression" ? java_frame_id : request.number({L"arguments",L"variablesReference"}).value_or(0);
                const auto name = request.string({L"arguments",*command == L"setExpression" ? L"expression" : L"name"}).value_or(L"");
                const auto value = request.string({L"arguments",L"value"});
                if (name.empty() || !value) throw std::runtime_error("Supply a variable name and value.");
                Object result;
                if (java_frames.count(reference)) {
                    if (!java || !java_suspended || live.StoppedThread()) throw std::runtime_error("Java is not available for mutation.");
                    const Value frame{java_frames.at(reference)};
                    const auto id = [&](const wchar_t* key) { return JdwpSession::ParseId(frame.string({key}).value_or(L"")); };
                    result = java->SetLocal(id(L"threadId"),id(L"id"),id(L"typeId"),id(L"methodId"),id(L"codeIndex"),name,*value);
                    java_objects.clear();
                } else {
                    if (!live.StoppedThread()) throw std::runtime_error("Native process is not stopped.");
                    const auto locals_ref = *command == L"setExpression" && native_local_refs.count(reference) ? native_local_refs.at(reference) : reference;
                    std::vector<NativeLocal> locals;
                    if (native_local_frames.count(locals_ref)) {
                        const auto [thread,depth] = native_local_frames.at(locals_ref); locals = native_locals(thread,depth);
                    } else if (*command == L"setVariable" && native_children.count(reference)) {
                        locals = live.NativeChildren(native_children.at(reference),0,1000);
                    } else throw std::runtime_error("Select a current native local or member scope.");
                    const NativeLocal* target = nullptr;
                    for (const auto& local : locals) if (local.name == name) {
                        if (target) throw std::runtime_error("Ambiguous native variable name.");
                        target = &local;
                    }
                    if (!target) throw std::runtime_error("Native variable is not in scope.");
                    const auto changed = live.SetNativeValue(*target,*value);
                    clear_native_values();
                    result = std::get<Object>(native_variables({changed}).front().data);
                }
                result.erase(L"name");
                response.emplace(L"body", Value{std::move(result)});
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"evaluate" && java_frames.count(java_frame_id)) {
            try {
                if (!java || !java_suspended || live.StoppedThread()) throw std::runtime_error("Java is not available for inspection.");
                const auto locals = java_local_values(Value{java_frames.at(java_frame_id)});
                const auto expression = request.string({L"arguments", L"expression"}).value_or(L"");
                const auto result = EvaluateValue(expression,[&](auto name) { return java_lookup(locals,name); });
                if (result) {
                    Object body{{L"result", Value{*result}}, {L"variablesReference", Value{0.0}}};
                    for (auto& variable : expand_references(locals)) if (variable.string({L"name"}) == expression) {
                        if (auto ref = variable.number({L"variablesReference"})) body[L"variablesReference"] = Value{*ref};
                        break;
                    }
                    response.emplace(L"body", Value{std::move(body)});
                } else if (const auto condition = EvaluateCondition(expression,[&](auto name) { return java_lookup(locals,name); }); condition && !expression.empty())
                    response.emplace(L"body", Value{Object{{L"result", Value{std::wstring(*condition ? L"true" : L"false")}}, {L"variablesReference", Value{0.0}}}});
                else throw std::runtime_error("Java watch supports local names and integer/boolean comparisons.");
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && live.StoppedThread() && *command == L"evaluate" &&
                   (native_local_refs.count(java_frame_id) || !java_frame_id) &&
                   !request.string({L"arguments", L"expression"}).value_or(L"").starts_with(L"$")) {
            try {
                const auto [thread, depth] = java_frame_id ? native_local_frames.at(native_local_refs.at(java_frame_id)) : std::pair{live.StoppedThread(), 0u};
                const auto locals = native_locals(thread, depth);
                const auto expression = request.string({L"arguments", L"expression"}).value_or(L"");
                const auto lookup = [&](auto name) { return native_lookup(locals,name); };
                if (const auto local = native_expression(locals, expression)) {
                    auto variable = native_variables({*local}).front();
                    Object body{{L"result", Value{variable.string({L"value"}).value_or(L"<unavailable>")}}, {L"variablesReference", Value{variable.number({L"variablesReference"}).value_or(0)}}};
                    if (local->address) body[L"memoryReference"] = Value{HexAddress(local->address)};
                    if (!local->type_name.empty()) body[L"type"] = Value{local->type_name};
                    response.emplace(L"body", Value{std::move(body)});
                } else if (auto result = EvaluateValue(expression, lookup)) {
                    response.emplace(L"body", Value{Object{{L"result", Value{*result}}, {L"variablesReference", Value{0.0}}}});
                } else if (const auto condition = EvaluateCondition(expression,lookup); condition && !expression.empty())
                    response.emplace(L"body", Value{Object{{L"result", Value{std::wstring(*condition ? L"true" : L"false")}}, {L"variablesReference", Value{0.0}}}});
                else throw std::runtime_error("Expression is outside the read-only native evaluator or has no live location.");
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && live.StoppedThread() &&
                   (*command == L"variables" || *command == L"evaluate")) {
            try {
                const auto reference = *command == L"variables" ? request.number({L"arguments", L"variablesReference"}).value_or(0) : java_frame_id;
                const auto target = native_register_frames.find(reference);
                if (target == native_register_frames.end()) {
                    if (*command == L"variables") throw std::runtime_error(reference == 0 ? "This variable has no children (variablesReference is zero)." : "Variable reference has expired or is unknown.");
                    throw std::runtime_error("Register evaluation requires a current native top frame.");
                }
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
                    const auto key = std::pair{id,static_cast<unsigned>(index)};
                    auto frame_it = native_frame_ids.find(key);
                    if (frame_it == native_frame_ids.end()) {
                        const auto frame_id = references.Allocate();
                        if (!index) native_register_frames[frame_id] = id;
                        const auto local_ref = references.Allocate();
                        native_local_refs[frame_id] = local_ref; native_local_frames[local_ref] = key;
                        frame_it = native_frame_ids.emplace(key,frame_id).first;
                    }
                    const auto frame_id = frame_it->second;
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
                else { clear_native_frames(); }
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && *command == L"continue" && live.StoppedThread()) {
            if (requested_thread && requested_thread != live.StoppedThread()) error = L"Select the stopped native thread.";
            else if (!live.ContinueDebugStop()) error = L"Could not resume the native target.";
            else { clear_native_frames(); response.emplace(L"body", Value{Object{{L"allThreadsContinued", Value{!java_suspended}}}}); }
        } else if (initialized && *command == L"attach") {
            try {
                const auto pid = request.number({L"arguments", L"processId"}).value_or(0);
                if (!(pid > 0 && pid <= MAXDWORD && std::floor(pid) == pid)) throw std::runtime_error("Supply a valid native processId.");
                if (live.Running() || java) throw std::runtime_error("A debug target is already active.");
                source_paths = read_source_mappings(request); live.SetSourcePaths(source_paths);
                live.Attach(static_cast<DWORD>(pid), request.string({L"arguments", L"symbolPath"}).value_or(L""));
                stop_on_entry = request.boolean({L"arguments", L"stopOnEntry"}).value_or(true);
                waiting_at_loader = false; report_exit = true; sent_output = 0;
                clear_native_frames(); native_bound.clear(); native_data_ids.clear();
                thread_registry.Clear(DebugBackend::Native);
                for (auto& [path, points] : native_sources) for (auto& point : points) { point.addresses.clear(); point.policy.hits = 0; }
                for (auto& point : native_functions) { point.address = 0; point.policy.hits = 0; }
                session.Start(live.Pid()); last_launch.reset(); notify_process = notify_attach = true;
                process_name = L"Process " + std::to_wstring(live.Pid());
            } catch (const std::exception& failure) { error = winand::decode_text(failure.what()); }
        } else if (initialized && (*command == L"launch" || *command == L"restart")) {
            const bool restarting = *command == L"restart";
            if (restarting && last_launch) {
                auto previous = *last_launch;
                // DAP restart may carry a replacement launch configuration.
                if (const auto* args = request.lookup({L"arguments", L"arguments"}); args && std::holds_alternative<Object>(args->data))
                    std::get<Object>(previous.data)[L"arguments"] = *args;
                request = std::move(previous);
            }
            const auto program = request.string({L"arguments", L"program"});
            const bool mixed = request.boolean({L"arguments", L"mixedDebug"}).value_or(true);
            const auto* no_debug = request.lookup({L"arguments", L"noDebug"});
            const auto* diagnostic = no_debug ? std::get_if<bool>(&no_debug->data) : nullptr;
            if (restarting && !last_launch) {
                error = L"Restart is available only for a previous launch.";
            } else if (request.lookup({L"arguments", L"javaPort"})) {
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
                    java_roots.clear(); observed_java_sources.clear();
                    if (roots_value) {
                        const auto* roots = std::get_if<Value::Array>(&roots_value->data);
                        if (!roots) throw std::runtime_error("javaSourcePaths must be an array of paths");
                        for (const auto& root : *roots) { const auto* path = std::get_if<std::wstring>(&root.data); if (!path) throw std::runtime_error("Invalid Java source path"); java_roots.emplace_back(*path); }
                    }
                    auto mappings = read_source_mappings(request);
                    if (restarting) {
                        if (!live.EndForRestart()) throw std::runtime_error("Could not stop the previous launch for restart.");
                        java_listener.reset(); java.reset(); reset_java_bindings(); java_holds.clear(); java_suspended = java_initial_stop = false;
                        java_names.clear(); java_threads.clear(); java_thread_ids.clear(); thread_registry.Clear(DebugBackend::Java);
                        java_frames.clear(); java_objects.clear(); java_exception.reset(); java_step = java_exception_request = 0;
                    }
                    if (live.Running()) throw std::runtime_error("A launch is already running.");
                    if (java) throw std::runtime_error("A Java session is already attached.");
                    clear_native_frames(); native_bound.clear();
                    thread_registry.Clear(DebugBackend::Native); native_data_ids.clear();
                    for (auto& [path, points] : native_sources) for (auto& point : points) { point.addresses.clear(); point.policy.hits = 0; }
                    for (auto& point : native_functions) { point.address = 0; point.policy.hits = 0; }
                    for (auto& [path, source] : java_sources) { source.prepare = source.inner_prepare = 0; for (auto& point : source.points) { point.requests.clear(); point.bound.clear(); point.policy.hits = 0; } }
                    const bool debugging = !(diagnostic && *diagnostic);
                    std::unique_ptr<JdwpListener> listener;
                    if (debugging && mixed) listener = std::make_unique<JdwpListener>();
                    source_paths = std::move(mappings); live.SetSourcePaths(source_paths);
                    live.Launch(*program, debugging, listener ? listener->Port() : 0, request.string({L"arguments", L"symbolPath"}).value_or(L""));
                    java_listener = std::move(listener); java_exception_request = 0;
                    session.Start(live.Pid());
                    last_launch = request;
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
        response.emplace(L"seq", Value{++sequence});
        const bool success = error.empty();
        response.emplace(L"success", Value{success});
        if (!error.empty()) response.emplace(L"message", Value{std::move(error)});
        if (!WriteFrame(socket, std::move(response))) return 1;
        if (notify_initialized) event(L"initialized");
        if (notify_java_pause) java_stop(paused_java_thread, L"pause", true);
        if (notify_process) {
            profiler.Reset();
            event(L"process", {{L"name", Value{std::move(process_name)}},
                               {L"systemProcessId", Value{static_cast<double>(live.Pid())}},
                               {L"isLocalProcess", Value{true}},
                               {L"startMethod", Value{std::wstring(notify_attach ? L"attach" : L"launch")}}});
        }
        if (disconnect && success) return 0;
    }
}

} // namespace winand::devtools
