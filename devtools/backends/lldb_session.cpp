#include "lldb_session.h"
#include "lldb_router.h"
#include "dap_ids.h"
#include "managed_worker.h"
#include "console_output.h"
#include "source_policy.h"
#include "dap_transport.h"
#include "json.h"
#include "process_inspector.h"
#include "process_profiler.h"

#include <algorithm>
#include <iterator>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <map>
#include <thread>
#include <cstdio>
#include <cstddef>
#include <cmath>
#include <cwchar>
#include <optional>
#include <memory>
#include <stdexcept>
#include <vector>
#include <set>

namespace winand::devtools {
namespace {
using Object = Value::Object;
using Array = Value::Array;
constexpr std::wstring_view java_exception_classes = L"winand.java.classes";

void AddJavaExceptionTypes(std::set<std::wstring>& types, std::wstring_view list) {
    if (list.size() > 4096) throw std::runtime_error("Java exception class list is too long");
    while (!list.empty()) {
        const auto comma = list.find(L',');
        auto item = list.substr(0, comma);
        list = comma == list.npos ? std::wstring_view{} : list.substr(comma + 1);
        const auto first = item.find_first_not_of(L" \t\r\n");
        if (first == item.npos) continue;
        item = item.substr(first, item.find_last_not_of(L" \t\r\n") - first + 1);
        if (item.starts_with(L'L') && item.ends_with(L';')) {
            item.remove_prefix(1);
            item.remove_suffix(1);
        }
        if (item.empty() || item.find_first_of(L";[ \t\r\n") != item.npos)
            throw std::runtime_error("Use comma-separated Java class names or JVM class signatures");
        std::wstring name(item);
        std::replace(name.begin(), name.end(), L'.', L'/');
        if (name.starts_with(L'/') || name.ends_with(L'/') || name.find(L"//") != name.npos)
            throw std::runtime_error("Invalid Java exception class name");
        types.insert(L"L" + name + L";");
        if (types.size() > 64) throw std::runtime_error("Too many Java exception classes");
    }
}

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { Reset(); }
    void Reset(HANDLE next = nullptr) noexcept {
        if (value && value != INVALID_HANDLE_VALUE) ::CloseHandle(value);
        value = next;
    }
};
void Pipe(Handle& reader, Handle& writer, bool child_reads) {
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    if (!::CreatePipe(&reader.value, &writer.value, &attributes, 65536) ||
        !::SetHandleInformation(child_reads ? writer.value : reader.value, HANDLE_FLAG_INHERIT, 0))
        throw std::runtime_error("Cannot create LLDB worker pipes");
}
class Worker {
public:
    explicit Worker(const std::filesystem::path& executable) {
        if (!executable.is_absolute() || !std::filesystem::is_regular_file(executable) ||
            executable.wstring().find(L'"') != std::wstring::npos)
            throw std::runtime_error("LLDB worker must be an existing absolute executable path");
        Handle child_input, child_output, errors;
        Pipe(child_input, input_, true);
        Pipe(output_, child_output, false);
        if (!::DuplicateHandle(::GetCurrentProcess(), ::GetStdHandle(STD_ERROR_HANDLE),
            ::GetCurrentProcess(), &errors.value, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
            SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
            errors.Reset(::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &attributes,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        }
        if (!errors.value || errors.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open LLDB stderr");
        // Only the three worker stdio handles are inheritable. Never inherit the
        // IDE connection, other runtime handles or a debugger-owned listener.
        SIZE_T bytes = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) throw std::runtime_error("Cannot size LLDB process attributes");
        auto storage = std::make_unique<std::byte[]>(bytes);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
        if (!::InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
            throw std::runtime_error("Cannot initialize LLDB process attributes");
        struct Attributes { LPPROC_THREAD_ATTRIBUTE_LIST value; ~Attributes() { ::DeleteProcThreadAttributeList(value); } } cleanup{attributes};
        HANDLE inherited[] = {child_input.value, child_output.value, errors.value};
        if (!::UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
            sizeof(inherited), nullptr, nullptr)) throw std::runtime_error("Cannot restrict LLDB handle inheritance");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = child_input.value;
        startup.StartupInfo.hStdOutput = child_output.value;
        startup.StartupInfo.hStdError = errors.value;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION process{};
        auto command = L"\"" + executable.wstring() + L"\"";
        // Child processes inherit the process error mode. Missing loader DLLs
        // must fail in the debugger log, not block VS Code in a modal dialog.
        const auto old_mode = ::GetErrorMode();
        ::SetErrorMode(old_mode | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        const auto started = ::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &process);
        const auto start_error = started ? ERROR_SUCCESS : ::GetLastError();
        ::SetErrorMode(old_mode);
        if (!started)
            throw std::runtime_error("Could not start the LLDB worker (Windows error " + std::to_string(start_error) + ")");
        process_.Reset(process.hProcess);
        Handle thread(process.hThread);
        try { writer_ = std::thread([this] { WriteLoop(); }); }
        catch (...) { ::TerminateProcess(process_.value, 1); throw; }
    }
    ~Worker() {
        {
            const std::lock_guard lock(write_mutex_);
            stopping_ = true;
            outgoing_.clear();
            queued_bytes_ = 0;
        }
        write_ready_.notify_one();
        // Blocking pipe writes run off the dispatch thread. Cancel the writer
        // before closing its handle; repeated cancellation also covers the
        // small race between checking stopping_ and issuing WriteFile.
        if (writer_.joinable()) {
            const auto until = ::GetTickCount64() + 2000;
            while (::WaitForSingleObject(writer_.native_handle(), 10) == WAIT_TIMEOUT) {
                ::CancelSynchronousIo(writer_.native_handle());
                if (::GetTickCount64() >= until) ::TerminateProcess(process_.value, 1);
            }
            writer_.join();
        }
        input_.Reset();
        // On disconnect, LLDB owns target termination/detachment. Drain its
        // remaining output while giving the worker a bounded shutdown period.
        if (process_.value) {
            const auto until = ::GetTickCount64() + 2000;
            while (::WaitForSingleObject(process_.value, 0) == WAIT_TIMEOUT && ::GetTickCount64() < until) {
                char buffer[4096]; DWORD available = 0, read = 0;
                if (::PeekNamedPipe(output_.value, nullptr, 0, nullptr, &available, nullptr) && available)
                    ::ReadFile(output_.value, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &read, nullptr);
                else ::Sleep(10);
            }
            if (::WaitForSingleObject(process_.value, 0) == WAIT_TIMEOUT) {
                ::TerminateProcess(process_.value, 1);
                ::WaitForSingleObject(process_.value, 2000);
            }
        }
    }
    void Send(const Object& message) {
        const auto text = winand::encode_text(Value{message}.serialize(0), winand::Encoding::Utf8);
        auto encoded = DapFraming::Encode(text);
        {
            const std::lock_guard lock(write_mutex_);
            if (write_failed_ || stopping_) throw std::runtime_error("LLDB worker input closed");
            constexpr size_t limit = DapFraming::max_output + 4096;
            if (encoded.size() > limit - queued_bytes_) throw std::runtime_error("LLDB worker input queue is full");
            queued_bytes_ += encoded.size();
            outgoing_.push_back(std::move(encoded));
        }
        write_ready_.notify_one();
    }
    InputState Next(std::string& payload) {
        if (const auto state = framing_.Next(payload); state != InputState::Waiting) return state;
        DWORD available = 0;
        if (!::PeekNamedPipe(output_.value, nullptr, 0, nullptr, &available, nullptr))
            return framing_.Empty() ? InputState::End : InputState::Invalid;
        if (!available) {
            if (::WaitForSingleObject(process_.value, 0) == WAIT_OBJECT_0)
                return framing_.Empty() ? InputState::End : InputState::Invalid;
            return write_failed_ ? InputState::Invalid : InputState::Waiting;
        }
        char bytes[4096]; DWORD read = 0;
        if (!::ReadFile(output_.value, bytes, (std::min)(available, static_cast<DWORD>(sizeof(bytes))), &read, nullptr) || !read)
            return framing_.Empty() ? InputState::End : InputState::Invalid;
        if (!framing_.Append(std::string_view(bytes, read))) return InputState::Invalid;
        return framing_.Next(payload);
    }
    std::string Failure() const {
        DWORD code = 0;
        if (::WaitForSingleObject(process_.value, 250) != WAIT_OBJECT_0 ||
            !::GetExitCodeProcess(process_.value, &code))
            return "LLDB worker closed its pipe or sent invalid DAP framing";
        char status[16]{};
        std::snprintf(status, sizeof(status), "0x%08lx", static_cast<unsigned long>(code));
        std::string message = std::string("LLDB worker exited (status ") + status + ")";
        if (code == 0xc0000135UL) message += ": required DLL missing; rebuild winand_devtools_lldb_stage";
        else if (code == 0xc000007bUL) message += ": incompatible native DLL or executable architecture";
        else if (code == 0xc0000139UL) message += ": required DLL entry point missing";
        return message;
    }
private:
    void WriteLoop() noexcept {
        try {
            for (;;) {
                std::string message;
                {
                    std::unique_lock lock(write_mutex_);
                    write_ready_.wait(lock,[&] { return stopping_ || !outgoing_.empty(); });
                    if (stopping_) return;
                    message = std::move(outgoing_.front()); outgoing_.pop_front();
                    queued_bytes_ -= message.size();
                }
                std::string_view pending(message);
                while (!pending.empty()) {
                    { const std::lock_guard lock(write_mutex_); if (stopping_) return; }
                    DWORD written = 0;
                    if (!::WriteFile(input_.value,pending.data(),static_cast<DWORD>((std::min)(pending.size(),size_t(65536))),&written,nullptr) || !written) {
                        write_failed_ = true; return;
                    }
                    pending.remove_prefix(written);
                }
            }
        } catch (...) { write_failed_ = true; }
    }
    Handle input_, output_, process_;
    std::thread writer_;
    std::mutex write_mutex_;
    std::condition_variable write_ready_;
    std::deque<std::string> outgoing_;
    size_t queued_bytes_ = 0;
    bool stopping_ = false;
    std::atomic<bool> write_failed_{false};
    DapFraming framing_{DapFraming::max_output};
};
Object Decode(std::string_view payload) {
    auto value = winand::JsonDeserializer::Deserialize(winand::utf16(payload));
    auto* object = std::get_if<Object>(&value.data);
    if (!object) throw std::runtime_error("DAP message is not an object");
    return std::move(*object);
}
uint32_t Number(const Value& message, Value::PathInit path) {
    const auto value = message.number(path);
    if (!value) throw std::runtime_error("Missing DAP sequence number");
    return LldbRouter::Sequence(*value);
}
Value Text(std::wstring_view text) { return Value{std::wstring(text)}; }

std::filesystem::path EnvironmentPath(const wchar_t* name) {
    const auto length = ::GetEnvironmentVariableW(name,nullptr,0);
    if (!length || length > 32768) return {};
    std::wstring text(length,L'\0');
    const auto copied = ::GetEnvironmentVariableW(name,text.data(),length);
    if (!copied || copied >= length) return {};
    text.resize(copied);
    return std::filesystem::path(text);
}

class SourcePresentation {
public:
    void Configure(const Value& request) {
        *this = SourcePresentation{};
        just_my_code_ = request.boolean({L"arguments",L"justMyCode"}).value_or(true);
        allow_unverified_ = request.boolean({L"arguments",L"allowUnverifiedExternalSources"}).value_or(false);
        root_ = request.string({L"arguments",L"debuggerRoot"}).value_or(L"");
        if (!root_.is_absolute()) root_.clear();
        // VS Code is often launched outside a Developer Command Prompt.
        sources_.AddRoot(EnvironmentPath(L"VCToolsInstallDir"));
        const auto add_vs = [&](const std::filesystem::path& path) {
            if (path.is_absolute()) sources_.AddChildren(path / L"VC/Tools/MSVC");
        };
        const auto add_sdk = [&](const std::filesystem::path& path) {
            if (!path.is_absolute()) return;
            sources_.AddChildren(path / L"Include");
            sources_.AddChildren(path / L"Source");
        };
        add_vs(EnvironmentPath(L"VSINSTALLDIR"));
        add_sdk(EnvironmentPath(L"WindowsSdkDir"));
        for (const auto* name : {L"ProgramFiles",L"ProgramFiles(x86)"}) {
            const auto root = EnvironmentPath(name);
            if (!root.is_absolute()) continue;
            add_sdk(root / L"Windows Kits/10");
            std::error_code error;
            size_t versions = 0;
            for (std::filesystem::directory_iterator it(root / L"Microsoft Visual Studio",error),end;
                 !error && it != end && versions++ < 32; it.increment(error)) {
                for (const auto* edition : {L"Community",L"Professional",L"Enterprise",L"BuildTools",L"Preview",L"Insiders"})
                    add_vs(it->path() / edition);
            }
        }
        // Setup instance metadata is a best-effort way of discovering custom
        // installation locations, e.g. Visual Studio on D:. No subprocess or
        // unrestricted recursive drive search. The env and explicit roots
        // remain available if Setup changes its private metadata format.
        const auto program_data = EnvironmentPath(L"ProgramData");
        if (program_data.is_absolute()) {
            const auto instances = program_data / L"Microsoft/VisualStudio/Packages/_Instances";
            std::error_code error;
            size_t count = 0;
            for (std::filesystem::directory_iterator it(instances,error),end;
                 !error && it != end && count++ < 64; it.increment(error)) {
                const auto state = it->path() / L"state.json";
                std::error_code size_error;
                if (std::filesystem::file_size(state,size_error) > 2 * 1024 * 1024 || size_error) continue;
                try {
                    const auto instance = winand::JsonDeserializer::Load(state);
                    if (const auto path = instance.string({L"installationPath"})) add_vs(*path);
                } catch (...) {} // Optional discovery, not a launch prerequisite.
            }
        }
        if (const auto* roots = request.lookup({L"arguments",L"externalSourceRoots"})) {
            const auto* items = std::get_if<Array>(&roots->data);
            if (!items || items->size() > 64) throw std::runtime_error("Invalid externalSourceRoots");
            for (const auto& item : *items) {
                const auto* path = std::get_if<std::wstring>(&item.data);
                if (!path || !std::filesystem::path(*path).is_absolute()) throw std::runtime_error("External source roots must be absolute paths");
                sources_.AddRoot(*path);
            }
        }
    }
    bool JustMyCode() const noexcept { return just_my_code_; }
    bool AllowUnverified() const noexcept { return allow_unverified_; }
    Array Describe(std::wstring_view recorded) const {
        Array paths;
        for (const auto& path : sources_.Candidates(recorded)) paths.push_back(Text(path.wstring()));
        return paths;
    }
    std::vector<std::wstring> Apply(Object& message) {
        std::vector<std::wstring> notices;
        const auto body = message.find(L"body");
        if (body == message.end()) return notices;
        auto* object = std::get_if<Object>(&body->second.data);
        if (!object) return notices;
        const auto stack = object->find(L"stackFrames");
        if (stack == object->end()) return notices;
        auto* frames = std::get_if<Array>(&stack->second.data);
        if (!frames) return notices;
        for (auto& entry : *frames) {
            auto* frame = std::get_if<Object>(&entry.data);
            if (!frame || entry.string({L"presentationHint"}) == L"label") continue;
            const auto name = entry.string({L"name"}).value_or(L"Unknown frame");
            const auto recorded = entry.string({L"source",L"path"}).value_or(L"");
            const auto reference = entry.number({L"source",L"sourceReference"}).value_or(0);
            const bool external = ExternalSource(recorded,name);
            bool available = reference > 0;
            bool unverified = false;
            if (!available && !recorded.empty()) {
                std::filesystem::path path(recorded);
                if (!path.is_absolute() && root_.is_absolute() && !path.has_root_name()) path = root_ / path;
                if (path.is_absolute() && SourceExists(path)) {
                    available = true;
                    if (auto* source = std::get_if<Object>(&frame->at(L"source").data)) (*source)[L"path"] = Text(path.lexically_normal().wstring());
                } else if (external) {
                    const auto key = SourceKey(recorded);
                    auto cached = candidates_.find(key);
                    if (cached == candidates_.end() && candidates_.size() < 256)
                        cached = candidates_.emplace(key,sources_.Candidates(recorded)).first;
                    const std::vector<std::filesystem::path> empty;
                    const auto& candidates = cached == candidates_.end() ? empty : cached->second;
                    // LLDB 21's native DAP does not emit PDB source checksums.
                    // Do not silently substitute a different CRT revision. A
                    // user may explicitly opt into a unique candidate for browsing.
                    if (allow_unverified_ && candidates.size() == 1 && SourceExists(candidates.front())) {
                        auto& source = std::get<Object>(frame->at(L"source").data);
                        source[L"path"] = Text(candidates.front().wstring());
                        source[L"origin"] = Text(L"Installed external source (unverified revision)");
                        available = true; unverified = true;
                    }
                    if (!available && !candidates.empty() && reported_.insert(key).second) {
                        auto notice = L"[WinAnd] External source unavailable: " + recorded + L". Installed candidate";
                        if (candidates.size() == 1) notice += L": " + candidates.front().wstring();
                        else notice += L"s: " + std::to_wstring(candidates.size()) + L" (ambiguous)";
                        notice += L". Use an exact-version sourceFileMap; no automatic substitution was made.\n";
                        notices.push_back(std::move(notice));
                    }
                }
            }
            if (!available) {
                // VS Code can open disassembly from instructionPointerReference.
                // Never invent a sourceReference or remove the frame/its ID.
                frame->erase(L"source");
                (*frame)[L"line"] = Value{0.0}; (*frame)[L"column"] = Value{0.0};
                (*frame)[L"name"] = Text(name + (external ? L" [External Code: source unavailable]" : L" [Source unavailable]"));
                if (just_my_code_) (*frame)[L"presentationHint"] = Text(L"subtle");
            } else if (unverified || (external && just_my_code_)) {
                (*frame)[L"name"] = Text(name + (unverified ? L" [External Code: unverified source]" : L" [External Code]"));
                if (just_my_code_) (*frame)[L"presentationHint"] = Text(L"subtle");
            }
        }
        return notices;
    }
private:
    ExternalSources sources_;
    std::filesystem::path root_;
    std::set<std::wstring> reported_;
    std::map<std::wstring,std::vector<std::filesystem::path>> candidates_;
    bool just_my_code_ = true, allow_unverified_ = false;
};

// The broker owns the private ART endpoint and normalizes the environment.
void NormalizeLaunch(Object& message, bool launch, const std::wstring& endpoint) {
    auto& value = message.try_emplace(L"arguments", Value{Object{}}).first->second;
    auto* args = std::get_if<Object>(&value.data);
    if (!args) throw std::runtime_error("Launch arguments must be an object");
    if (args->contains(L"javaPort")) throw std::runtime_error("WinAnd owns the private ART listener; javaPort is not supported");
    if (const auto* mapping = value.lookup({L"sourceFileMap"}); mapping && !args->contains(L"sourceMap")) {
        const auto* entries = std::get_if<Object>(&mapping->data);
        if (!entries || entries->size() > 256) throw std::runtime_error("Invalid sourceFileMap");
        std::vector<std::pair<std::wstring,std::wstring>> paths;
        for (const auto& [from, to] : *entries) {
            const auto* path = std::get_if<std::wstring>(&to.data);
            if (from.empty() || !path || path->empty()) throw std::runtime_error("Invalid sourceFileMap entry");
            paths.emplace_back(from, *path);
        }
        std::stable_sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
        Array source_map;
        for (const auto& [from,to] : paths) source_map.emplace_back(Array{Text(from),Text(to)});
        args->emplace(L"sourceMap", Value{std::move(source_map)});
    }
    if (!launch && !args->contains(L"pid")) {
        if (const auto pid = value.number({L"processId"})) args->emplace(L"pid", Value{*pid});
    }
    // Summaries can execute expensive type formatting on every locals refresh.
    // Explicit launch settings still override this default.
    args->try_emplace(L"enableAutoVariableSummaries", Value{false});
    // debuggerRoot is a working directory, not a recorded source prefix.
    // LLDB reverse-maps breakpoints through sourcePath/sourceMap. Inventing
    // a "." mapping here can turn valid absolute PDB paths into relative
    // paths and leave every breakpoint unresolved. Preserve explicit maps.
    const auto mode = value.boolean({L"justMyCode"}).value_or(true);
    if (args->contains(L"justMyCode") && !value.boolean({L"justMyCode"}).has_value())
        throw std::runtime_error("justMyCode must be a boolean");
    auto& commands = args->try_emplace(L"preRunCommands",Value{Array{}}).first->second;
    auto* existing = std::get_if<Array>(&commands.data);
    if (!existing) throw std::runtime_error("preRunCommands must be an array");
    Array policy;
    for (const auto& command : SourceStepCommands(mode)) policy.push_back(Text(command));
    policy.insert(policy.end(),std::make_move_iterator(existing->begin()),std::make_move_iterator(existing->end()));
    commands = Value{std::move(policy)};
    if (launch) {
        auto& env = args->try_emplace(L"env", Value{Object{}}).first->second;
        const auto is_endpoint = [](const std::wstring& name) { return ::_wcsicmp(name.c_str(), L"WINAND_ART_JDWP_CONNECT") == 0; };
        const auto is_inspection = [](const std::wstring& name) { return ::_wcsicmp(name.c_str(), L"WINAND_DEVTOOLS_INSPECT") == 0; };
        if (auto* variables = std::get_if<Object>(&env.data)) {
            std::erase_if(*variables, [&](const auto& item) { return is_endpoint(item.first); });
            variables->emplace(L"WINAND_ART_JDWP_CONNECT", Text(endpoint));
            if (std::none_of(variables->begin(), variables->end(), [&](const auto& item) { return is_inspection(item.first); }))
                variables->emplace(L"WINAND_DEVTOOLS_INSPECT", Text(L"1"));
        } else if (auto* variables = std::get_if<Array>(&env.data)) {
            bool inspect = false;
            for (auto it = variables->begin(); it != variables->end();) {
                const auto* entry = std::get_if<std::wstring>(&it->data);
                if (!entry) throw std::runtime_error("Invalid LLDB environment entry");
                const auto name = entry->substr(0, entry->find(L'='));
                if (is_endpoint(name)) it = variables->erase(it);
                else { inspect |= is_inspection(name); ++it; }
            }
            variables->push_back(Text(L"WINAND_ART_JDWP_CONNECT=" + endpoint));
            if (!inspect) variables->push_back(Text(L"WINAND_DEVTOOLS_INSPECT=1"));
        } else throw std::runtime_error("Invalid LLDB launch environment");
    }
    for (const auto* field : {L"nativeBackend", L"mixedDebug", L"debugNative", L"sourceFileMap", L"sourcePaths", L"javaSourcePaths", L"javaDecompiledIndex", L"processId", L"symbolPath", L"justMyCode", L"allowUnverifiedExternalSources", L"externalSourceRoots"}) args->erase(field);
}
size_t Page(const Value& request, const wchar_t* key, size_t fallback, size_t minimum, size_t maximum) {
    const auto value = request.number({L"arguments", key}).value_or(double(fallback));
    if (!(value >= double(minimum) && value <= double(maximum) && std::floor(value) == value))
        throw std::runtime_error("Invalid inspection page or interval");
    return static_cast<size_t>(value);
}
}

int RunLldbSession(SOCKET socket, const std::filesystem::path& executable) {
    try {
        Worker worker(executable);
        DapInput client(socket);
        LldbRouter router;
        ProcessProfiler profiler;
        SourcePresentation sources;
        SessionIds ids;
        DWORD pid = 0;
        bool stopped = false, initialized = false, initialized_event_sent = false;
        std::optional<uint32_t> disconnect, launch_request;
        bool managed_launch = false, waiting_reported = false;
        uint64_t launched_at = 0;
        uint64_t stop_epoch = 0;
        std::map<uint32_t,uint64_t> resume_requests;
        const auto send = [&](Object message) {
            if (!WriteFrame(socket, std::move(message))) throw std::runtime_error("WinAnd client connection closed");
        };
        ManagedWorker managed(ids);
        std::map<std::wstring,ConsoleOutput> consoles;
        std::deque<Value> diagnostics;
        const auto readable = [&](std::wstring_view json) -> std::optional<std::wstring> {
            try {
                auto record = winand::JsonDeserializer::Deserialize(json);
                const auto detail = record.string({L"message"});
                if (record.number({L"protocolVersion"}) != 1 || !detail || !record.string({L"event"})) return {};
                auto line = std::wstring(L"[WinAnd");
                if (const auto stage = record.string({L"stage"}); stage && !stage->empty()) line += L" " + *stage;
                line += L"] ";
                if (const auto level = record.string({L"severity"}); level && *level != L"information") line += *level + L": ";
                if (const auto module = record.string({L"module"}); module && !module->empty()) line += *module + L": ";
                line += *detail;
                if (const auto symbol = record.string({L"symbol"}); symbol && !symbol->empty()) line += L" (" + *symbol + L")";
                if (diagnostics.size() == 64) diagnostics.pop_front();
                diagnostics.push_back(std::move(record));
                return line;
            } catch (...) { return {}; }
        };
        const auto reply = [&](const Value& request, Object body, std::wstring error = {}) {
            Object response{{L"seq", Value{double(router.Next())}}, {L"type", Text(L"response")},
                {L"request_seq", Value{double(Number(request,{L"seq"}))}}, {L"command", Text(request.string({L"command"}).value_or(L""))},
                {L"success", Value{error.empty()}}};
            if (error.empty()) response.emplace(L"body", Value{std::move(body)});
            else response.emplace(L"message", Text(error));
            send(std::move(response));
        };
        std::string payload;
        for (;;) {
            bool progress = false;
            // Bounded batches keep client commands and profiling responsive.
            for (unsigned i = 0; i < 32; ++i) {
                const auto state = worker.Next(payload);
                if (state == InputState::Waiting) break;
                if (state != InputState::Ready) throw std::runtime_error(worker.Failure());
                progress = true;
                auto message = Decode(payload);
                const Value view{message};
                const auto type = view.string({L"type"});
                bool native_continued = false;
                if (type == L"event") {
                    const auto event = view.string({L"event"});
                    if (event == L"initialized") {
                        if (initialized_event_sent) continue;
                        initialized_event_sent = true;
                    } else if (event == L"output") {
                        const auto body_it = message.find(L"body");
                        auto* body = body_it == message.end() ? nullptr : std::get_if<Object>(&body_it->second.data);
                        const auto output = view.string({L"body",L"output"});
                        const auto category = view.string({L"body",L"category"}).value_or(L"console");
                        if (body && output && (category == L"stdout" || category == L"stderr" || category == L"console")) {
                            auto formatted = consoles[category].Append(*output,readable);
                            // LLDB can concatenate incomplete-type errors without a newline.
                            if (category != L"stdout" && formatted.starts_with(L"error: ")) {
                                constexpr std::wstring_view marker = L"does not have a complete definition.error: ";
                                size_t at = 0;
                                while ((at = formatted.find(marker,at)) != formatted.npos) {
                                    at += marker.size() - 7; formatted.insert(at,L"\n"); ++at;
                                }
                            }
                            if (formatted.empty()) continue;
                            (*body)[L"output"] = Text(formatted);
                        }
                    } else if (event == L"process") {
                        const auto next = view.number({L"body", L"systemProcessId"}).value_or(0);
                        if (next > 0 && next <= MAXDWORD && std::floor(next) == next) {
                            if (pid != DWORD(next)) { profiler.Reset(); pid = DWORD(next); launched_at = ::GetTickCount64(); waiting_reported = false; }
                            managed.Target(pid,stopped);
                        }
                    } else if (event == L"stopped") { ++stop_epoch; ids.InvalidateFrames(); stopped = true; managed.Target(pid,true); }
                    else if (event == L"continued") { native_continued = stopped; if (stopped) ids.InvalidateFrames(); stopped = false; managed.Target(pid,false); }
                    else if (event == L"exited" || event == L"terminated") {
                        for (auto& [category,console] : consoles) if (auto tail = console.Flush(); !tail.empty())
                            send({{L"seq",Value{double(router.Next())}},{L"type",Text(L"event")},{L"event",Text(L"output")},
                                {L"body",Value{Object{{L"category",Text(category)},{L"output",Text(tail)}}}}});
                        profiler.Stop(); managed.Reset(); ids.ClearNative(); resume_requests.clear(); pid = 0; stopped = false; managed.Target(0,false);
                    }
                } else if (type == L"response" && view.string({L"command"}) == L"initialize") {
                    initialized = view.boolean({L"success"}).value_or(false);
                    if (initialized) {
                        auto& body = std::get<Object>(message.try_emplace(L"body",Value{Object{}}).first->second.data);
                        auto& filters = std::get<Array>(body.try_emplace(L"exceptionBreakpointFilters",Value{Array{}}).first->second.data);
                        filters.emplace_back(Object{{L"filter",Text(L"winand.java.uncaught")},{L"label",Text(L"Uncaught Java exceptions")},{L"default",Value{true}}});
                        filters.emplace_back(Object{{L"filter",Text(L"winand.java.caught")},{L"label",Text(L"Caught Java exceptions")},{L"default",Value{false}}});
                        filters.emplace_back(Object{{L"filter",Text(java_exception_classes)},
                            {L"label",Text(L"Java exception classes")},{L"default",Value{false}},
                            {L"supportsCondition",Value{true}},
                            {L"conditionDescription",Text(L"Comma-separated class names, e.g. java.lang.ExceptionInInitializerError")}});
                        body[L"supportsExceptionFilterOptions"] = Value{true};
                        body[L"supportsExceptionInfoRequest"] = Value{true};
                        // Restart currently cannot recreate the private ART endpoint.
                        body[L"supportsRestartRequest"] = Value{false};
                    }
                }
                if (type == L"response") {
                    if (const auto request_id = view.number({L"request_seq"}); request_id) {
                        const auto resume = resume_requests.find(LldbRouter::Sequence(*request_id));
                        if (resume != resume_requests.end()) {
                            if (view.boolean({L"success"}).value_or(false) && stopped && resume->second == stop_epoch) {
                                ids.InvalidateFrames(); stopped = false; native_continued = true; managed.Target(pid,false);
                            }
                            resume_requests.erase(resume);
                        }
                    }
                }
                if (type == L"response" && launch_request && view.number({L"request_seq"}) == double(*launch_request)) {
                    if (!view.boolean({L"success"}).value_or(false)) { managed.Reset(); managed_launch = false; }
                    launch_request.reset();
                }
                if (type == L"response" && view.string({L"command"}) == L"stackTrace" && view.boolean({L"success"}).value_or(false)) {
                    for (auto& notice : sources.Apply(message))
                        send({{L"seq",Value{double(router.Next())}},{L"type",Text(L"event")},{L"event",Text(L"output")},
                            {L"body",Value{Object{{L"category",Text(L"console")},{L"output",Text(notice)}}}}});
                }
                RemapNativeMessage(message,ids);
                if (type == L"response" && view.string({L"command"}) == L"threads" && managed.Connected()) {
                    try {
                        auto java = managed.Threads();
                        auto& body = std::get<Object>(message.try_emplace(L"body",Value{Object{}}).first->second.data);
                        auto& threads = std::get<Array>(body.try_emplace(L"threads",Value{Array{}}).first->second.data);
                        threads.insert(threads.end(),std::make_move_iterator(java.begin()),std::make_move_iterator(java.end()));
                        if (!threads.empty()) { message[L"success"] = Value{true}; message.erase(L"message"); }
                    } catch (const std::exception& failure) { std::fprintf(stderr,"Java thread refresh: %s\n",failure.what()); }
                }
                if (managed.Suspended() && (native_continued || (type == L"response" && view.string({L"command"}) == L"continue"))) {
                    if (auto it = message.find(L"body"); it != message.end()) if (auto* body = std::get_if<Object>(&it->second.data)) (*body)[L"allThreadsContinued"] = Value{false};
                }
                message[L"seq"] = Value{double(type == L"request" ? router.Reverse(Number(view,{L"seq"})) : router.Next())};
                send(std::move(message));
                if (type == L"response" && view.string({L"command"}) == L"initialize" &&
                    view.boolean({L"success"}).value_or(false) && !initialized_event_sent) {
                    initialized_event_sent = true;
                    send({{L"seq", Value{double(router.Next())}}, {L"type", Text(L"event")},
                        {L"event", Text(L"initialized")}});
                }
                if (native_continued) managed.NativeContinued();
                if (type == L"response" && disconnect && view.number({L"request_seq"}) == double(*disconnect)) {
                    if (view.boolean({L"success"}).value_or(false)) return 0;
                    disconnect.reset();
                }
            }
            for (auto& result : managed.Drain()) {
                progress = true;
                if (result.request) reply(*result.request,std::move(result.body),std::move(result.error));
                else {
                    // A Windows stop wins presentation until LLDB continues.
                    // NativeContinued will re-emit an outstanding managed stop.
                    if (stopped && result.event == L"stopped") continue;
                    send({{L"seq",Value{double(router.Next())}},{L"type",Text(L"event")},
                        {L"event",Text(result.event)},{L"body",Value{std::move(result.body)}}});
                }
            }
            if (managed_launch && pid && !stopped && !managed.Connected() && !waiting_reported && launched_at && ::GetTickCount64() - launched_at >= 30000) {
                waiting_reported = true;
                send({{L"seq",Value{double(router.Next())}},{L"type",Text(L"event")},{L"event",Text(L"output")},
                    {L"body",Value{Object{{L"category",Text(L"console")},{L"output",Text(L"[WinAnd] Still waiting for ART to connect to the private JDWP listener. The VM may be initializing; native debugging remains available.\n")}}}}});
            }
            profiler.Tick(stopped || managed.Suspended());
            switch (client.Next(payload)) {
            case InputState::End: return 0;
            case InputState::Invalid: return 1;
            case InputState::Waiting: if (!progress) ::Sleep(5); continue;
            case InputState::Ready: break;
            }
            auto message = Decode(payload);
            const Value request{message};
            if (request.string({L"type"}) == L"response") {
                message[L"request_seq"] = Value{double(router.Reply(Number(request,{L"request_seq"})))};
                worker.Send(message);
                continue;
            }
            if (request.string({L"type"}) != L"request") throw std::runtime_error("Invalid DAP client message type");
            const auto command = request.string({L"command"}).value_or(L"");
            const auto id = Number(request,{L"seq"});
            try {
                if (ManagedSession::IsRequest(request)) {
                    if (!initialized) throw std::runtime_error("Initialize WinAnd first");
                    if (stopped && command != L"setBreakpoints" && command != L"source")
                        throw std::runtime_error("Resume the native stop before inspecting or stepping Java.");
                    managed.Request(request);
                    continue;
                }
                if (command.starts_with(L"winand/")) {
                    if (!initialized) throw std::runtime_error("Initialize the WinAnd session first");
                    Object result;
                    if (command == L"winand/diagnostics") {
                        result = {{L"events",Value{Array(diagnostics.begin(),diagnostics.end())}}};
                    } else if (command == L"winand/sourceCandidates") {
                        result = {{L"paths",Value{sources.Describe(request.string({L"arguments",L"path"}).value_or(L""))}}};
                    } else if (command == L"winand/backendInfo") {
                        result = {{L"nativeBackend",Text(L"lldb")}, {L"worker",Text(executable.wstring())},
                            {L"justMyCode",Value{sources.JustMyCode()}}, {L"allowUnverifiedExternalSources",Value{sources.AllowUnverified()}},
                            {L"managedDebugging",Value{managed.Connected()}}, {L"managedRequested",Value{managed_launch}}, {L"pid",Value{double(pid)}}};
                    } else if (command == L"winand/profileStart" || command == L"winand/profileStop" || command == L"winand/profileRead") {
                        if (command == L"winand/profileStart") {
                            if (!pid) throw std::runtime_error("No LLDB inspection target");
                            profiler.Start(pid, static_cast<unsigned>(Page(request,L"intervalMs",500,100,60000)),
                                request.boolean({L"arguments",L"sampleInstructionPointers"}).value_or(false));
                            profiler.Tick(stopped || managed.Suspended());
                        } else if (command == L"winand/profileStop") profiler.Stop();
                        result = profiler.Read(Page(request,L"offset",0,0,100000000),Page(request,L"count",16,1,16));
                    } else {
                        if (!pid) throw std::runtime_error("LLDB has not reported an active process");
                        ProcessInspector inspector(pid);
                        if (command == L"winand/inspectProcess") result = inspector.Metrics();
                        else if (command == L"winand/inspectWindows") result = {{L"windows",Value{inspector.Windows()}}};
                        else if (command == L"winand/inspectVfs") result = inspector.Vfs();
                        else if (command == L"winand/inspectVfsDirectory") result = inspector.VfsDirectory(
                            request.string({L"arguments",L"guest"}).value_or(L""), Page(request,L"offset",0,0,1000000),Page(request,L"count",100,1,256));
                        else if (command == L"winand/inspectApp") {
                            result = inspector.Application();
                            if (const auto path = Value{result}.string({L"executable"}); path && !path->empty()) {
                                try { result.emplace(L"package",Value{InspectPackage(*path)}); }
                                catch (const std::exception& failure) { result.emplace(L"packageError",Text(winand::decode_text(failure.what()))); }
                            }
                        } else throw std::runtime_error("This WinAnd request is not supported by the LLDB backend");
                    }
                    reply(request, std::move(result));
                    continue;
                }
                if (command == L"launch" || command == L"attach") {
                    if (pid || launch_request) throw std::runtime_error("A debug target is already active");
                    const bool launch = command == L"launch";
                    std::wstring endpoint;
                    managed_launch = launch && !request.boolean({L"arguments",L"noDebug"}).value_or(false);
                    if (managed_launch) endpoint = managed.Prepare(request);
                    try { sources.Configure(request); NormalizeLaunch(message,launch,endpoint); }
                    catch (...) { managed.Reset(); managed_launch = false; throw; }
                    launch_request = id;
                } else if (command == L"configurationDone") managed.ConfigurationDone();
                else if (command == L"restart") throw std::runtime_error("Start a new session to recreate the private ART endpoint");
                else if (command == L"setExceptionBreakpoints") {
                    auto& args = std::get<Object>(message.at(L"arguments").data);
                    bool java_uncaught = false;
                    bool java_caught = false;
                    std::set<std::wstring> java_types;
                    const auto take_java_filter = [&](std::wstring_view name) {
                        if (name == L"winand.java.uncaught") { java_uncaught = true; return true; }
                        if (name == L"winand.java.caught") { java_caught = true; return true; }
                        return name == java_exception_classes;
                    };
                    if (auto it = args.find(L"filters"); it != args.end()) {
                        auto& filters = std::get<Array>(it->second.data);
                        std::erase_if(filters,[&](const Value& filter) {
                            const auto* name = std::get_if<std::wstring>(&filter.data);
                            return name && take_java_filter(*name);
                        });
                    }
                    if (auto it = args.find(L"filterOptions"); it != args.end()) {
                        auto& options = std::get<Array>(it->second.data);
                        std::erase_if(options,[&](const Value& option) {
                            const auto filter = option.string({L"filterId"}).value_or(L"");
                            if (filter == java_exception_classes)
                                AddJavaExceptionTypes(java_types, option.string({L"condition"}).value_or(L""));
                            return take_java_filter(filter);
                        });
                    }
                    managed.SetExceptions(java_caught, java_uncaught, std::move(java_types));
                } else if (command == L"disconnect") {
                    if (stopped && managed.Connected() && request.boolean({L"arguments",L"terminateDebuggee"}) == false)
                        throw std::runtime_error("Resume the native stop before detaching from a live ART VM");
                    managed.Reset();
                }
                RemapNativeRequest(message,ids);
            } catch (const std::exception& failure) {
                reply(request, {}, winand::decode_text(failure.what()));
                continue;
            }
            if (command == L"disconnect") disconnect = id;
            if (command == L"continue" || command == L"next" || command == L"stepIn" || command == L"stepOut" || command == L"stepBack" || command == L"reverseContinue" || command == L"goto") {
                if (resume_requests.size() >= 256) { reply(request,{},L"Too many pending execution requests"); continue; }
                resume_requests.emplace(id,stop_epoch);
            }
            // The process remains stopped until LLDB confirms continuation.
            worker.Send(message);
        }
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "WinAnd LLDB backend: %s\n", failure.what());
        return 1;
    }
}

} // namespace winand::devtools
