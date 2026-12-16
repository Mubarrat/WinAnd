#include "managed_session.h"
#include "jdwp_run_state.h"
#include "encoding.h"
#include "source_paths.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <regex>
#include <stdexcept>

namespace winand::devtools {
namespace {
using Object = Value::Object;
using Array = Value::Array;
Value Text(std::wstring_view text) { return Value{std::wstring(text)}; }
const Array* Items(const Value& value, Value::PathInit path) {
    const auto* field = value.lookup(path);
    return field ? std::get_if<Array>(&field->data) : nullptr;
}
size_t Page(const Value& value, const wchar_t* field, size_t fallback, size_t maximum) {
    const auto number = value.number({L"arguments",field}).value_or(double(fallback));
    if (!(number >= 0 && number <= double(maximum) && std::floor(number) == number))
        throw std::runtime_error("Invalid Java page range");
    return static_cast<size_t>(number);
}
uint64_t Id(const Value& frame, const wchar_t* name) {
    return JdwpSession::ParseId(frame.string({name}).value_or(L""));
}
std::optional<std::wstring> Lookup(const Array& locals, std::wstring_view name) {
    std::optional<std::wstring> result;
    for (const auto& local : locals) if (local.string({L"name"}) == name) {
        if (result) return {}; // Never choose an ambiguous lexical local.
        result = local.string({L"value"});
    }
    return result;
}

std::wstring ExceptionMessage(JdwpSession& java, uint64_t object) {
    std::set<uint64_t> visited;
    std::wstring result;
    for (unsigned depth = 0; object && depth < 8 && visited.insert(object).second; ++depth) {
        const auto signature = java.ObjectSignature(object);
        const auto fields = java.ExpandObject(object, 'L', 0, 128);
        std::wstring message;
        uint64_t cause = 0;
        for (const auto& field : fields) {
            const auto name = field.string({L"name"}).value_or(L"");
            if (name == L"detailMessage") {
                message = field.string({L"value"}).value_or(L"");
                if (message.size() >= 2 && message.front() == L'"' && message.back() == L'"')
                    message = message.substr(1, message.size() - 2);
            } else if (name == L"cause") {
                const auto id = field.string({L"objectId"});
                if (id) cause = JdwpSession::ParseId(*id);
            }
        }
        if (!message.empty()) {
            if (!result.empty()) result += L"\nCaused by: ";
            result += signature + L": " + message;
        }
        object = cause;
    }
    return result;
}
}

std::wstring ManagedSession::Prepare(const Value& launch) {
    if (java_ || listener_) throw std::runtime_error("Managed launch is already active");
    roots_.clear();
    if (const auto* roots = Items(launch,{L"arguments",L"javaSourcePaths"})) {
        if (roots->size() > 64) throw std::runtime_error("Too many Java source roots");
        for (const auto& value : *roots) if (const auto* root = std::get_if<std::wstring>(&value.data)) {
            const std::filesystem::path path(*root);
            if (path.is_absolute()) roots_.push_back(path);
        }
    }
    jadx_.reset(); decompiled_sources_.clear();
    if (const auto index = launch.string({L"arguments",L"javaDecompiledIndex"}); index && !index->empty())
        jadx_ = JadxSourceIndex::Read(*index);
    entry_ = launch.boolean({L"arguments",L"stopOnEntry"}).value_or(false);
    configured_ = false;
    listener_ = std::make_unique<JdwpListener>();
    return L"127.0.0.1:" + std::to_wstring(listener_->Port());
}

void ManagedSession::Reset(bool can_dispose) noexcept {
    if (java_ && !can_dispose && Suspended()) {
        try { Resume(); } catch (...) {}
    }
    if (java_ && can_dispose) try { java_->Dispose(); } catch (...) {}
    listener_.reset(); java_.reset(); threads_.clear(); cached_threads_.clear(); frames_.clear(); objects_.clear();
    jadx_.reset(); decompiled_sources_.clear();
    holds_.clear(); pending_clear_.clear(); exception_.reset(); exception_request_ = step_ = 0;
    stopped_thread_ = 0; stop_reason_.clear(); exceptions_dirty_ = bindings_dirty_ = true;
    for (auto& [path,source] : sources_) {
        source.prepare = source.inner_prepare = 0;
        for (auto& point : source.points) { point.requests.clear(); point.locations.clear(); point.policy.hits = 0; }
    }
}

double ManagedSession::Thread(uint64_t id) {
    if (!id) throw std::runtime_error("Invalid Java thread ID");
    if (auto it = threads_.find(id); it != threads_.end()) return it->second;
    if (threads_.size() >= 4096) throw std::runtime_error("Too many Java thread identities");
    const auto value = ids_.Allocate(); threads_.emplace(id,value); return value;
}
void ManagedSession::RefreshThreads() {
    Array next; std::set<uint64_t> seen;
    for (const auto& item : java_->Threads()) {
        const auto raw = Id(item,L"id"); seen.insert(raw);
        const bool fresh = !threads_.contains(raw);
        const auto id = Thread(raw);
        next.emplace_back(Object{{L"id",Value{id}},{L"name",Text(L"Java: " + item.string({L"name"}).value_or(JdwpSession::FormatId(raw)))}});
        if (fresh) event_(L"thread",{{L"reason",Text(L"started")},{L"threadId",Value{id}}});
    }
    for (auto it = threads_.begin(); it != threads_.end();) {
        if (!seen.contains(it->first)) {
            event_(L"thread",{{L"reason",Text(L"exited")},{L"threadId",Value{it->second}}});
            it = threads_.erase(it);
        } else ++it;
    }
    cached_threads_ = std::move(next);
}
Array ManagedSession::Threads(bool native_stopped) {
    if (java_ && !native_stopped) RefreshThreads();
    return cached_threads_;
}
std::wstring ManagedSession::Signature(const std::filesystem::path& source) const {
    // Original Java source only. JADX-generated line numbers must not become
    // runtime line-table positions by accident.
    std::ifstream file(source,std::ios::binary);
    if (!file) throw std::runtime_error("Java breakpoint requires an accessible original source file");
    std::string bytes(65536,'\0'); file.read(bytes.data(),static_cast<std::streamsize>(bytes.size())); bytes.resize(static_cast<size_t>(file.gcount()));
    if (bytes.find("// WinAnd JADX reconstructed source") != bytes.npos || bytes.find("/* JADX") != bytes.npos || bytes.find("/* jadx") != bytes.npos || bytes.find("// JADX") != bytes.npos)
        throw std::runtime_error("Reconstructed Java sources cannot use original JDWP line numbers");
    std::smatch match; std::wstring prefix;
    if (std::regex_search(bytes,match,std::regex(R"(\bpackage\s+([A-Za-z_$][\w$]*(?:\.[A-Za-z_$][\w$]*)*)\s*;)"))) {
        prefix = winand::decode_text(match[1].str());
        std::replace(prefix.begin(),prefix.end(),L'.',L'/'); prefix += L'/';
    }
    return L"L" + prefix + source.stem().wstring() + L";";
}
std::optional<std::wstring> ManagedSession::SourcePath(std::wstring_view recorded) const {
    const std::filesystem::path relative(recorded);
    if (relative.is_absolute() || relative.has_root_name()) return {};
    for (const auto& part : relative) if (part == L"..") return {};
    std::set<std::wstring> candidates;
    SourcePaths paths;
    for (const auto& root : roots_) if (auto existing = paths.Existing((root/relative).wstring())) candidates.insert(*existing);
    // Explicit original-source breakpoints can supply source files outside roots.
    for (const auto& [path, source] : sources_) {
        if (SourcePaths::Normalize(path).ends_with(L"/" + SourcePaths::Normalize(std::wstring(recorded))))
            if (auto existing = paths.Existing(path)) candidates.insert(*existing);
    }
    if (candidates.size() == 1) return *candidates.begin();
    return {};
}
void ManagedSession::Bind(Source& source, std::wstring_view prepared) {
    if (source.points.empty()) return;
    const auto& outer = source.signature;
    if (!source.prepare) {
        auto pattern = outer.substr(1,outer.size()-2); std::replace(pattern.begin(),pattern.end(),L'/',L'.');
        source.prepare = java_->ClassPrepare(pattern);
        source.inner_prepare = java_->ClassPrepare(pattern+L"$*");
    }
    std::vector<std::wstring> signatures;
    if (prepared.empty()) {
        signatures.push_back(outer);
        auto nested = java_->LoadedNestedClasses(outer); signatures.insert(signatures.end(),nested.begin(),nested.end());
    } else if (prepared == outer || prepared.starts_with(outer.substr(0,outer.size()-1)+L"$")) signatures.emplace_back(prepared);
    for (auto& point : source.points) {
        const bool previous = !point.requests.empty();
        for (const auto& signature : signatures) for (const auto& location : java_->ResolveLine(signature,point.line)) {
            const auto key = std::make_tuple(location.type,location.method,location.index);
            if (point.locations.contains(key)) continue;
            point.requests.push_back(java_->Breakpoint(location)); point.locations.insert(key);
        }
        if (!previous && !point.requests.empty()) event_(L"breakpoint",{{L"reason",Text(L"changed")},{L"breakpoint",Value{Object{{L"id",Value{point.id}},{L"verified",Value{true}},{L"line",Value{double(point.line)}}}}}});
    }
}
void ManagedSession::Sync() {
    if (exceptions_dirty_) {
        if (exception_request_) { java_->Clear(4,exception_request_); exception_request_ = 0; }
        if (caught_exceptions_ || uncaught_exceptions_ || !exception_types_.empty())
            exception_request_ = java_->Exceptions(caught_exceptions_ || !exception_types_.empty(),
                                                   uncaught_exceptions_ || !exception_types_.empty());
        exceptions_dirty_ = false;
    }
    while (!pending_clear_.empty()) {
        auto [kind,id] = pending_clear_.back(); java_->Clear(kind,id); pending_clear_.pop_back();
    }
    if (bindings_dirty_) {
        for (auto& [path,source] : sources_) Bind(source);
        bindings_dirty_ = false;
    }
}
void ManagedSession::SetExceptions(bool caught, bool uncaught, std::set<std::wstring> types, bool native_stopped) {
    caught_exceptions_ = caught;
    uncaught_exceptions_ = uncaught;
    exception_types_ = std::move(types);
    exceptions_dirty_ = true;
    if (java_ && !native_stopped) Sync();
}
void ManagedSession::Resume() {
    while (!holds_.empty()) {
        const auto [policy,thread] = holds_.back();
        if (policy == 2) java_->Resume(); else if (policy == 1) java_->ResumeThread(thread);
        holds_.pop_back();
    }
    frames_.clear(); objects_.clear(); exception_.reset(); stopped_thread_ = 0; stop_reason_.clear();
}
void ManagedSession::Stop(uint64_t raw,std::wstring reason) {
    stopped_thread_ = Thread(raw); stop_reason_ = std::move(reason);
    frames_.clear(); objects_.clear();
    event_(L"stopped",{{L"reason",Text(stop_reason_)},{L"threadId",Value{stopped_thread_}},{L"allThreadsStopped",Value{false}},{L"description",Text(L"Java VM suspended; native process remains runnable")}});
}
void ManagedSession::NativeContinued() {
    // A native continue does not release JDWP suspension counts. Re-expose
    // the managed stop instead of silently resuming Java behind the IDE.
    if (Suspended() && stopped_thread_) event_(L"stopped",{{L"reason",Text(stop_reason_)},{L"threadId",Value{stopped_thread_}},{L"allThreadsStopped",Value{false}}});
}
void ManagedSession::Poll(unsigned long pid,bool native_stopped) {
    if (native_stopped || !configured_ || !pid) return;
    try {
        if (!java_ && listener_) {
            java_ = listener_->Poll(pid);
            if (java_) {
                listener_.reset();
                event_(L"output",{{L"category",Text(L"console")},{L"output",Text(L"[WinAnd] ART JDWP connected. Configuring managed breakpoints.\n")}});
            }
        }
        if (!java_) return;
        Sync();
        const auto events = java_->PollEvents();
        if (events.empty()) return;
        const auto policy = events.front().policy;
        uint64_t thread = 0, stop_thread = 0; std::wstring reason;
        std::optional<JdwpEvent> failure;
        for (const auto& event : events) {
            if (event.thread && !thread) thread = event.thread;
            if (event.kind == 99) { Reset(); return; }
        }
        if (policy) holds_.emplace_back(policy,thread);
        for (const auto& event : events) {
            if (event.kind == 90) {
                event_(L"output",{{L"category",Text(L"console")},{L"output",Text(entry_ ? L"[WinAnd] ART stopped at VM start.\n" : L"[WinAnd] ART VM start received; releasing startup suspension.\n")}});
                if (entry_) { reason = L"entry"; stop_thread = event.thread; }
            }
            if (event.kind == 1 && event.request == step_) { reason = L"step"; stop_thread = event.thread; }
            if (event.kind == 8) for (auto& [path,source] : sources_) Bind(source,event.signature);
            if (event.kind == 4 && event.request == exception_request_) {
                const bool caught = event.catch_location.type != 0;
                // Class initializers can throw on the first use of a type.
                // Match the event object itself without waiting for class preparation.
                if ((caught ? caught_exceptions_ : uncaught_exceptions_) ||
                    (!exception_types_.empty() && exception_types_.contains(java_->ObjectSignature(event.exception))))
                    failure = event;
            }
            if (event.kind == 2) {
                bool known = false, stop = false; std::optional<Array> locals;
                const auto lookup = [&](std::wstring_view name) -> std::optional<std::wstring> {
                    if (!locals) try {
                        auto stack = java_->Stack(JdwpSession::FormatId(event.thread));
                        if (stack.empty()) locals = Array{};
                        else { const auto& f = stack.front(); locals = java_->Locals(Id(f,L"threadId"),Id(f,L"id"),Id(f,L"typeId"),Id(f,L"methodId"),Id(f,L"codeIndex")); }
                    } catch (...) { locals = Array{}; }
                    return Lookup(*locals,name);
                };
                for (auto& [path,source] : sources_) for (auto& point : source.points) {
                    if (std::find(point.requests.begin(),point.requests.end(),event.request) == point.requests.end()) continue;
                    known = true; const auto decision = point.policy.Hit(lookup); stop |= decision.stop;
                    if (decision.output) event_(L"output",{{L"category",Text(L"console")},{L"output",Text(*decision.output+L"\n")}});
                }
                if (!known || stop) { reason = L"breakpoint"; stop_thread = event.thread; }
            }
        }
        if (failure) { reason = L"exception"; stop_thread = failure->thread; }
        if (policy && stop_thread) {
            if (step_) { java_->Clear(1,step_); step_ = 0; }
            exception_ = failure; RefreshThreads(); Stop(stop_thread,reason);
        } else if (policy) {
            // Only release this composite event, not an earlier user pause.
            if (policy == 2) java_->Resume(); else if (thread) java_->ResumeThread(thread);
            holds_.pop_back();
            // Startup should not wait on name lookups while VM_START is held.
            if (std::any_of(events.begin(),events.end(),[](const JdwpEvent& event) { return event.kind == 90; })) RefreshThreads();
        }
    } catch (const JdwpTransportError& failure) {
        event_(L"output",{{L"category",Text(L"stderr")},{L"output",Text(L"[WinAnd] Managed debugging disconnected: "+winand::decode_text(failure.what())+L"\n")}});
        Reset(false);
    } catch (const std::exception& failure) {
        event_(L"output",{{L"category",Text(L"stderr")},{L"output",Text(L"WinAnd JDWP: "+winand::decode_text(failure.what())+L"\n")}});
        Reset(true);
    }
}
Array ManagedSession::Locals(double frame) {
    const Value value{frames_.at(frame)};
    return java_->Locals(Id(value,L"threadId"),Id(value,L"id"),Id(value,L"typeId"),Id(value,L"methodId"),Id(value,L"codeIndex"));
}
Array ManagedSession::Expand(Array values) {
    for (auto& value : values) {
        auto* item = std::get_if<Object>(&value.data); if (!item) continue;
        const auto id = value.string({L"objectId"}); const auto tag = value.number({L"objectTag"});
        if (id && tag && objects_.size() < 100000) {
            const auto ref = ids_.Allocate(); objects_.emplace(ref,std::make_pair(JdwpSession::ParseId(*id),static_cast<unsigned>(*tag)));
            (*item)[L"variablesReference"] = Value{ref};
        }
        item->erase(L"objectId"); item->erase(L"objectTag");
    }
    return values;
}
bool ManagedSession::IsRequest(const Value& request) {
    const auto command = request.string({L"command"}).value_or(L"");
    if (command == L"winand/jdwpIdSizes" || command == L"winand/javaThreads" ||
        command == L"winand/javaStack" || command == L"winand/suspendJava" ||
        command == L"winand/resumeJava") return true;
    const auto source_ref = request.number({L"arguments",L"sourceReference"}).value_or(request.number({L"arguments",L"source",L"sourceReference"}).value_or(0));
    if (SessionIds::IsManaged(source_ref) && (command == L"source" || command == L"setBreakpoints")) return true;
    if (command == L"setBreakpoints") {
        const auto path = request.string({L"arguments",L"source",L"path"}).value_or(L"");
        return SourcePaths::Equal(std::filesystem::path(path).extension().wstring(),L".java");
    }
    const auto thread = request.number({L"arguments",L"threadId"}).value_or(0);
    const auto frame = request.number({L"arguments",L"frameId"}).value_or(0);
    const auto ref = request.number({L"arguments",L"variablesReference"}).value_or(0);
    return SessionIds::IsManaged(frame) || SessionIds::IsManaged(ref) || SessionIds::IsManaged(thread);
}
Object ManagedSession::Request(const Value& request,bool native_stopped) {
    const auto command = request.string({L"command"}).value_or(L"");
    const auto source_ref = request.number({L"arguments",L"sourceReference"}).value_or(request.number({L"arguments",L"source",L"sourceReference"}).value_or(0));
    if (command == L"source" && decompiled_sources_.contains(source_ref))
        return {{L"content",Text(JadxSourceIndex::Source(decompiled_sources_.at(source_ref)))},{L"mimeType",Text(L"text/x-java")}};
    if (command == L"setBreakpoints" && decompiled_sources_.contains(source_ref)) {
        Array results;
        if (const auto* points = Items(request,{L"arguments",L"breakpoints"})) for (const auto& point : *points)
            results.emplace_back(Object{{L"verified",Value{false}},{L"line",Value{point.number({L"line"}).value_or(0)}},{L"message",Text(L"JADX reconstructed source is inspection-only; original DEX identity is not verified")}});
        return {{L"breakpoints",Value{std::move(results)}}};
    }
    if (command == L"setBreakpoints") {
        const auto path = request.string({L"arguments",L"source",L"path"}).value_or(L"");
        const auto* points = Items(request,{L"arguments",L"breakpoints"});
        if (path.empty() || path.find(L'\0') != path.npos || !points || points->size() > 1024 || (sources_.size() >= 256 && !sources_.contains(path)))
            throw std::runtime_error("Invalid Java source breakpoints");
        Source replacement;
        if (!points->empty()) replacement.signature = Signature(path);
        Array results;
        for (const auto& item : *points) {
            const auto line = item.number({L"line"}).value_or(0);
            if (!(line >= 1 && line <= UINT32_MAX && std::floor(line) == line)) throw std::runtime_error("Invalid Java breakpoint line");
            BreakpointPolicy policy; policy.condition = item.string({L"condition"}).value_or(L"");
            policy.hit_condition = item.string({L"hitCondition"}).value_or(L"");
            policy.logpoint = bool(item.lookup({L"logMessage"})); policy.log_message = item.string({L"logMessage"}).value_or(L"");
            if (!policy.Valid()) throw std::runtime_error("Invalid Java breakpoint policy");
            replacement.points.push_back(Point{ids_.Allocate(),static_cast<unsigned>(line),std::move(policy),{}, {}});
        }
        if (const auto old = sources_.find(path); old != sources_.end()) {
            for (const auto& point : old->second.points) for (auto id : point.requests) pending_clear_.emplace_back(2,id);
            if (old->second.prepare) pending_clear_.emplace_back(8,old->second.prepare);
            if (old->second.inner_prepare) pending_clear_.emplace_back(8,old->second.inner_prepare);
        }
        sources_.insert_or_assign(path,std::move(replacement)); bindings_dirty_ = true;
        if (java_ && !native_stopped) Sync();
        for (const auto& point : sources_.at(path).points) results.emplace_back(Object{{L"id",Value{point.id}},{L"line",Value{double(point.line)}},{L"verified",Value{!point.requests.empty()}}});
        if (points->empty()) sources_.erase(path);
        return {{L"breakpoints",Value{std::move(results)}}};
    }
    if (native_stopped) throw std::runtime_error("Native Windows stop freezes ART. Resume native execution before inspecting Java.");
    if (!java_) throw std::runtime_error("ART JDWP has not connected");
    if (command == L"winand/jdwpIdSizes") return java_->IdSizes();
    if (command == L"winand/javaThreads")
        return {{L"threads", Value{java_->Threads()}}};
    if (command == L"winand/javaStack") {
        const auto thread_id = request.string({L"arguments", L"threadId"}).value_or(L"");
        return {{L"frames", Value{java_->Stack(thread_id)}}};
    }
    if (command == L"winand/suspendJava") {
        if (!Suspended()) {
            java_->Suspend();
            holds_.emplace_back(2, 0);
        }
        return {{L"suspended", Value{true}}};
    }
    if (command == L"winand/resumeJava") {
        if (Suspended()) Resume();
        return {{L"suspended", Value{false}}};
    }
    const auto thread = request.number({L"arguments",L"threadId"}).value_or(0);
    const auto frame = request.number({L"arguments",L"frameId"}).value_or(0);
    const auto ref = request.number({L"arguments",L"variablesReference"}).value_or(0);
    const auto raw = [&] {
        for (const auto& [key,id] : threads_) if (id == thread) return key;
        throw std::runtime_error("Unknown Java thread");
    };
    if (command == L"pause") {
        if (!Suspended()) { const auto id = raw(); java_->Suspend(); holds_.emplace_back(2,id); Stop(id,L"pause"); }
        return {};
    }
    if (!Suspended()) throw std::runtime_error("Java VM is not suspended");
    if (command == L"continue" || command == L"next" || command == L"stepIn" || command == L"stepOut") {
        const auto id = raw();
        if (step_) { java_->Clear(1,step_); step_ = 0; }
        if (command != L"continue") step_ = java_->Step(id,command == L"stepIn" ? 0 : command == L"next" ? 1 : 2,request.string({L"arguments",L"granularity"}) == L"instruction");
        Resume(); event_(L"continued",{{L"threadId",Value{thread}},{L"allThreadsContinued",Value{false}}});
        return {{L"allThreadsContinued",Value{false}}};
    }
    if (command == L"stackTrace") {
        const auto stack = java_->Stack(JdwpSession::FormatId(raw()));
        const auto start = Page(request,L"startFrame",0,4096), levels = Page(request,L"levels",0,4096);
        Array result;
        for (size_t i = start; i < stack.size() && (!levels || result.size() < levels); ++i) {
            if (frames_.size() >= 100000) throw std::runtime_error("Too many Java frame references");
            const auto handle = ids_.Allocate(); frames_.emplace(handle,std::get<Object>(stack[i].data));
            Object item{{L"id",Value{handle}},{L"name",Text(stack[i].string({L"name"}).value_or(L"Java"))},{L"line",Value{0.0}},{L"column",Value{0.0}}};
            if (auto source = stack[i].string({L"source",L"path"}); source) if (auto path = SourcePath(*source)) {
                item[L"source"] = Value{Object{{L"name",Text(std::filesystem::path(*path).filename().wstring())},{L"path",Text(*path)}}};
                item[L"line"] = Value{stack[i].number({L"line"}).value_or(0)}; item[L"column"] = Value{1.0};
            }
            if (!item.contains(L"source") && jadx_) {
                const auto name = stack[i].string({L"name"}).value_or(L"");
                const auto split = name.find(L";.");
                const auto original = stack[i].number({L"line"}).value_or(0);
                if (split != name.npos && original > 0 && original <= UINT32_MAX) {
                    if (auto mapped = jadx_->Find(name.substr(0,split+1),static_cast<unsigned>(original))) {
                        auto existing = std::find_if(decompiled_sources_.begin(),decompiled_sources_.end(),[&](const auto& entry) { return entry.second == mapped->path; });
                        double reference;
                        if (existing != decompiled_sources_.end()) reference = existing->first;
                        else {
                            if (decompiled_sources_.size() >= 50000) throw std::runtime_error("Too many reconstructed source references");
                            reference = ids_.Allocate(); decompiled_sources_.emplace(reference,mapped->path);
                        }
                        const auto source = stack[i].string({L"source",L"name"}).value_or(L"Reconstructed.java");
                        item[L"source"] = Value{Object{{L"name",Text(source+L" (JADX)")},{L"sourceReference",Value{reference}},{L"presentationHint",Text(L"deemphasize")},{L"origin",Text(L"Reconstructed from an explicitly supplied APK/DEX index; not verified original source")}}};
                        item[L"line"] = Value{double(mapped->line)}; item[L"column"] = Value{1.0};
                    }
                }
            }
            result.emplace_back(std::move(item));
        }
        return {{L"stackFrames",Value{std::move(result)}},{L"totalFrames",Value{double(stack.size())}}};
    }
    if (command == L"scopes" && frames_.contains(frame)) return {{L"scopes",Value{Array{Value{Object{{L"name",Text(L"Locals")},{L"variablesReference",Value{frame}},{L"expensive",Value{false}}}}}}}};
    if (command == L"variables") {
        if (frames_.contains(ref)) return {{L"variables",Value{Expand(Locals(ref))}}};
        if (objects_.contains(ref)) { const auto [id,tag] = objects_.at(ref); const auto count = Page(request,L"count",100,1000); return {{L"variables",Value{Expand(java_->ExpandObject(id,tag,static_cast<unsigned>(Page(request,L"start",0,0x7fffffff)),static_cast<unsigned>(count ? count : 100)))}}}; }
    }
    if (command == L"evaluate" && frames_.contains(frame)) {
        const auto expression = request.string({L"arguments",L"expression"}).value_or(L"");
        const auto locals = Locals(frame);
        const auto lookup = [&](std::wstring_view name) { return Lookup(locals,name); };
        if (auto value = EvaluateValue(expression,lookup)) {
            double result_ref = 0;
            for (const auto& item : Expand(locals)) if (item.string({L"name"}) == expression) { result_ref = item.number({L"variablesReference"}).value_or(0); break; }
            return {{L"result",Text(*value)},{L"variablesReference",Value{result_ref}}};
        }
        if (auto condition = EvaluateCondition(expression,lookup)) return {{L"result",Text(*condition ? L"true" : L"false")},{L"variablesReference",Value{0.0}}};
        throw std::runtime_error("Java expressions currently support local names and integer/boolean comparisons");
    }
    if ((command == L"setVariable" && frames_.contains(ref)) || (command == L"setExpression" && frames_.contains(frame))) {
        const Value value{frames_.at(command == L"setVariable" ? ref : frame)};
        const auto name = request.string({L"arguments",command == L"setVariable" ? L"name" : L"expression"}).value_or(L"");
        return java_->SetLocal(Id(value,L"threadId"),Id(value,L"id"),Id(value,L"typeId"),Id(value,L"methodId"),Id(value,L"codeIndex"),name,request.string({L"arguments",L"value"}).value_or(L""));
    }
    if (command == L"exceptionInfo" && exception_ && exception_->thread == raw()) {
        const auto signature = java_->ObjectSignature(exception_->exception);
        const bool caught = exception_->catch_location.type != 0;
        std::wstring message;
        try { message = ExceptionMessage(*java_, exception_->exception); }
        catch (const std::exception&) {}
        Object details{{L"typeName", Text(signature)}};
        if (!message.empty()) details.emplace(L"message", Text(message));
        return {{L"exceptionId",Text(signature)},{L"breakMode",Text(caught ? L"always" : L"unhandled")},
                {L"description",Text(message.empty()
                    ? (caught ? L"Caught Java exception" : L"Uncaught Java exception")
                    : message)},
                {L"details",Value{std::move(details)}}};
    }
    throw std::runtime_error("This request is not implemented for Java frames");
}

} // namespace winand::devtools
