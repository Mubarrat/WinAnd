#pragma once

#include "jdwp.h"
#include "session_ids.h"
#include "debug_values.h"
#include "jadx_source_index.h"
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <tuple>

namespace winand::devtools {

// JDWP owns only managed execution. All socket operations are gated by the
// broker's native stop state. No native debugger is installed by this class.
class ManagedSession {
public:
    using Event = std::function<void(std::wstring_view, Value::Object)>;
    ManagedSession(SessionIds& ids, Event event) : ids_(ids), event_(std::move(event)) {}
    std::wstring Prepare(const Value& launch);
    void Poll(unsigned long pid, bool native_stopped);
    void Reset(bool can_dispose = false) noexcept;
    bool Connected() const noexcept { return bool(java_); }
    bool Suspended() const noexcept { return !holds_.empty(); }
    void ConfigurationDone() noexcept { configured_ = true; }
    static bool IsRequest(const Value& request);
    Value::Object Request(const Value& request, bool native_stopped);
    Value::Array Threads(bool native_stopped);
    void SetExceptions(bool caught, bool uncaught, std::set<std::wstring> types, bool native_stopped);
    void NativeContinued();
private:
    struct Point {
        double id; unsigned line; BreakpointPolicy policy;
        std::vector<uint32_t> requests;
        std::set<std::tuple<uint64_t,uint64_t,uint64_t>> locations;
    };
    struct Source {
        std::wstring signature;
        uint32_t prepare = 0, inner_prepare = 0;
        std::vector<Point> points;
    };
    SessionIds& ids_;
    Event event_;
    std::unique_ptr<JdwpListener> listener_;
    std::unique_ptr<JdwpSession> java_;
    std::map<uint64_t,double> threads_;
    Value::Array cached_threads_;
    std::map<double,Value::Object> frames_;
    std::map<double,std::pair<uint64_t,unsigned>> objects_;
    std::map<std::wstring,Source> sources_;
    std::vector<std::filesystem::path> roots_;
    std::optional<JadxSourceIndex> jadx_;
    std::map<double,std::filesystem::path> decompiled_sources_;
    std::vector<std::pair<unsigned,uint64_t>> holds_;
    std::vector<std::pair<unsigned,uint32_t>> pending_clear_;
    std::optional<JdwpEvent> exception_;
    uint32_t exception_request_ = 0, step_ = 0;
    bool caught_exceptions_ = false, uncaught_exceptions_ = true;
    std::set<std::wstring> exception_types_;
    bool exceptions_dirty_ = true, configured_ = false, entry_ = false;
    bool bindings_dirty_ = false;
    double stopped_thread_ = 0;
    std::wstring stop_reason_;
    double Thread(uint64_t id);
    void RefreshThreads();
    void Bind(Source& source, std::wstring_view prepared = {});
    void Sync();
    void Resume();
    void Stop(uint64_t raw, std::wstring reason);
    std::wstring Signature(const std::filesystem::path& source) const;
    std::optional<std::wstring> SourcePath(std::wstring_view recorded) const;
    Value::Array Locals(double frame);
    Value::Array Expand(Value::Array values);
};

} // namespace winand::devtools
