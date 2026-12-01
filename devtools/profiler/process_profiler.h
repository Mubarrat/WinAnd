#pragma once

#include "process_inspector.h"
#include <deque>
#include <memory>
#include <optional>

namespace winand::devtools {

// Non-invasive time series. CPU time is cumulative OS accounting, not
// instruction or Java-method samples. Read in bounded pages.
class ProcessProfiler {
public:
    void Start(DWORD pid, unsigned interval_ms, bool sample_ip = false);
    void Tick(bool native_stopped = false);
    void Stop() noexcept { active_ = false; }
    void Reset() noexcept;
    Value::Object Read(size_t offset, size_t count) const;
    bool Active() const noexcept { return active_; }
private:
    std::unique_ptr<ProcessInspector> process_;
    std::deque<Value> samples_;
    size_t first_ = 0;
    uint64_t next_ = 0;
    unsigned interval_ = 0;
    bool active_ = false, sample_ip_ = false;
    size_t ip_cursor_ = 0;
    std::wstring error_;
};

} // namespace winand::devtools
