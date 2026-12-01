#include "process_profiler.h"
#include "encoding.h"

#include <algorithm>
#include <stdexcept>

namespace winand::devtools {
namespace {
constexpr size_t sample_limit = 1024;
// Only deltas from the same process/thread generation are meaningful.
void CpuDelta(Value::Object& current, const Value& previous, double elapsed) {
    if (!(elapsed > 0)) return;
    const Value now{current};
    const auto k = now.number({L"kernelCpuMs"}), u = now.number({L"userCpuMs"});
    const auto pk = previous.number({L"kernelCpuMs"}), pu = previous.number({L"userCpuMs"});
    const auto id = now.string({L"creationFileTime"});
    if (!id || id != previous.string({L"creationFileTime"}) || !k || !u || !pk || !pu || *k < *pk || *u < *pu) return;
    const auto delta = *k - *pk + *u - *pu;
    // 100% is one logical CPU; multithreaded work can exceed 100%.
    current[L"cpuPercentOfOneCore"] = Value{100.0 * delta / elapsed};
}
}
void ProcessProfiler::Start(DWORD pid, unsigned interval_ms, bool sample_ip) {
    if (interval_ms < 100 || interval_ms > 60000) throw std::runtime_error("Profile interval must be 100 to 60000 ms");
    auto target = std::make_unique<ProcessInspector>(pid);
    Reset(); process_ = std::move(target); interval_ = interval_ms; active_ = true; sample_ip_ = sample_ip;
}
void ProcessProfiler::Reset() noexcept {
    active_ = false; process_.reset(); samples_.clear(); first_ = 0; next_ = 0; interval_ = 0; error_.clear(); sample_ip_ = false; ip_cursor_ = 0;
}
void ProcessProfiler::Tick(bool native_stopped) {
    if (!active_ || !process_) return;
    const auto now = ::GetTickCount64();
    if (now < next_) return;
    next_ = now + interval_;
    try {
        auto sample = process_->Metrics();
        sample.emplace(L"nativeStopped",Value{native_stopped});
        if (sample_ip_ && !native_stopped) sample.emplace(L"wallClockIpSamples", Value{process_->SampleInstructionPointers(ip_cursor_)});
        if (sample.count(L"threads")) if (auto* threads = std::get_if<Value::Array>(&sample.at(L"threads").data); threads && threads->size() > 128) {
            threads->resize(128); sample.insert_or_assign(L"threadsTruncated",Value{true});
        }
        if (!samples_.empty()) {
            const auto& previous = samples_.back();
            const auto timestamp = Value{sample}.number({L"monotonicMs"}).value_or(double(now));
            const auto elapsed = timestamp - previous.number({L"monotonicMs"}).value_or(timestamp);
            CpuDelta(sample, previous, elapsed);
            const auto* old_threads = previous.lookup({L"threads"});
            const auto* old = old_threads ? std::get_if<Value::Array>(&old_threads->data) : nullptr;
            if (old && sample.count(L"threads")) {
                auto* threads = std::get_if<Value::Array>(&sample.at(L"threads").data);
                std::map<double,const Value*> by_id;
                for (const auto& thread : *old) if (const auto id = thread.number({L"id"})) by_id.emplace(*id,&thread);
                if (threads) for (auto& thread : *threads) {
                    const auto id = thread.number({L"id"});
                    auto* fields = std::get_if<Value::Object>(&thread.data);
                    if (id && fields && by_id.count(*id)) CpuDelta(*fields, *by_id.at(*id), elapsed);
                }
            }
        }
        samples_.emplace_back(std::move(sample));
        if (samples_.size() > sample_limit) { samples_.pop_front(); ++first_; }
        if (!process_->Running()) Stop();
    } catch (const std::exception& failure) {
        error_ = winand::decode_text(failure.what()); Stop();
    }
}
Value::Object ProcessProfiler::Read(size_t offset, size_t count) const {
    count = (std::min)(count, size_t(16));
    const auto start = (std::min)((std::max)(offset,first_),first_ + samples_.size());
    const auto end = (std::min)(start + count,first_ + samples_.size());
    Value::Array result;
    for (auto i = start; i < end; ++i) result.push_back(samples_[i-first_]);
    return {{L"active",Value{active_}}, {L"pid",Value{double(process_ ? process_->Pid() : 0)}},
        {L"intervalMs",Value{double(interval_)}}, {L"sampleInstructionPointers",Value{sample_ip_}}, {L"firstOffset",Value{double(first_)}}, {L"nextOffset",Value{double(end)}},
        {L"totalSamples",Value{double(first_+samples_.size())}}, {L"error",Value{error_}}, {L"samples",Value{std::move(result)}}};
}
} // namespace winand::devtools
