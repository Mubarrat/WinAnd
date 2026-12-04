#pragma once

#include "managed_session.h"
#include "jdwp_run_state.h"
#include "encoding.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace winand::devtools {

// The broker never makes a synchronous JDWP RPC. Only this thread owns the
// socket and managed references; the DAP writer stays on the broker thread.
class ManagedWorker {
public:
    struct Result {
        std::optional<Value> request;
        std::wstring event, error;
        Value::Object body;
    };
    explicit ManagedWorker(SessionIds& ids) : session_(ids,[this](std::wstring_view event, Value::Object body) {
        Publish({{},std::wstring(event),{},std::move(body)});
    }), thread_([this] { Run(); }) {}
    ~ManagedWorker() {
        state_.cancelled = true;
        { const std::lock_guard lock(mutex_); stopping_ = true; jobs_.clear(); }
        ready_.notify_one();
        thread_.join();
    }
    ManagedWorker(const ManagedWorker&) = delete;
    ManagedWorker& operator=(const ManagedWorker&) = delete;

    std::wstring Prepare(const Value& launch) {
        // This only creates a listener and reads local launch metadata. No
        // target is running yet, so waiting for this specific job is safe.
        auto promise = std::make_shared<std::promise<std::wstring>>();
        auto result = promise->get_future();
        Post([this,launch,promise](ManagedSession& session,bool) {
            try { state_.cancelled = false; promise->set_value(session.Prepare(launch)); }
            catch (...) { promise->set_exception(std::current_exception()); }
        });
        if (result.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("Managed listener setup timed out");
        return result.get();
    }
    void Target(unsigned long pid,bool stopped) noexcept {
        state_.native_stopped = stopped;
        pid_ = pid;
        ready_.notify_one();
    }
    bool Connected() const noexcept { return connected_; }
    bool Suspended() const noexcept { return suspended_; }
    void ConfigurationDone() { Post([](auto& session,bool) { session.ConfigurationDone(); }); }
    void SetExceptions(bool caught, bool uncaught, std::set<std::wstring> types) {
        Post([caught, uncaught, types = std::move(types)](auto& session, bool stopped) {
            session.SetExceptions(caught, uncaught, std::move(types), stopped);
        });
    }
    void NativeContinued() { Post([](auto& session,bool) { session.NativeContinued(); }); }
    void Reset() {
        // Cancel any in-flight transaction, including a wait for native resume.
        // A new target requires a new adapter (restart is not advertised).
        state_.cancelled = true;
        pid_ = 0;
        Post([](auto& session,bool) { session.Reset(); });
    }
    void Request(Value request) {
        Post([this,request=std::move(request)](ManagedSession& session,bool stopped) {
            try { Publish({request,{},{},session.Request(request,stopped)}); }
            catch (const JdwpTransportError& failure) {
                Publish({request,{},winand::decode_text(failure.what()),{}});
                session.Reset();
            }
            catch (const std::exception& failure) { Publish({request,{},winand::decode_text(failure.what()),{}}); }
        });
    }
    Value::Array Threads() {
        Value::Array result;
        { const std::lock_guard lock(mutex_); result = threads_; }
        // Do not poll all Java thread names on every IDE threads request.
        const auto now = std::chrono::steady_clock::now();
        if (Connected() && !state_.native_stopped && now >= next_refresh_) {
            next_refresh_ = now+std::chrono::seconds(2);
            Post([this](auto& session,bool stopped) {
                auto snapshot = session.Threads(stopped);
                const std::lock_guard lock(mutex_); threads_ = std::move(snapshot);
            });
        }
        return result;
    }
    std::vector<Result> Drain() {
        const std::lock_guard lock(mutex_);
        std::vector<Result> result;
        result.reserve(results_.size());
        while (!results_.empty()) { result.push_back(std::move(results_.front())); results_.pop_front(); }
        return result;
    }
private:
    using Job = std::function<void(ManagedSession&,bool)>;
    JdwpRunState state_;
    std::atomic<unsigned long> pid_{0};
    std::atomic<bool> connected_{false}, suspended_{false};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> jobs_;
    std::deque<Result> results_;
    Value::Array threads_;
    bool stopping_ = false;
    std::chrono::steady_clock::time_point next_refresh_{};
    ManagedSession session_;
    std::thread thread_;
    void Post(Job job) {
        { const std::lock_guard lock(mutex_);
          if (stopping_ || jobs_.size() >= 256) throw std::runtime_error("Managed request queue is full or closed");
          jobs_.push_back(std::move(job)); }
        ready_.notify_one();
    }
    void Publish(Result result) {
        const std::lock_guard lock(mutex_);
        if (stopping_) return;
        if (results_.size() >= 4096) throw std::runtime_error("Managed result queue exhausted");
        results_.push_back(std::move(result));
    }
    void Update() {
        connected_ = session_.Connected(); suspended_ = session_.Suspended();
        auto snapshot = session_.Threads(true); // cached only, no socket I/O
        const std::lock_guard lock(mutex_); threads_ = std::move(snapshot);
    }
    void Run() noexcept {
        JdwpRunScope scope(state_);
        try {
            for (;;) {
                Job job;
                {
                    std::unique_lock lock(mutex_);
                    ready_.wait_for(lock,std::chrono::milliseconds(10),[&] { return stopping_ || !jobs_.empty(); });
                    if (stopping_) break;
                    if (!jobs_.empty()) { job = std::move(jobs_.front()); jobs_.pop_front(); }
                }
                try {
                    if (job) job(session_,state_.native_stopped);
                    if (!state_.cancelled) session_.Poll(pid_,state_.native_stopped);
                    Update();
                } catch (const std::exception& failure) {
                    Publish({{},L"output",{},{{L"category",Value{std::wstring(L"stderr")}},{L"output",Value{std::wstring(L"WinAnd managed worker: ")+winand::decode_text(failure.what())+L"\n"}}}});
                    session_.Reset(); Update();
                }
            }
        } catch (...) { state_.cancelled = true; }
        session_.Reset();
        connected_ = false; suspended_ = false;
    }
};

} // namespace winand::devtools
