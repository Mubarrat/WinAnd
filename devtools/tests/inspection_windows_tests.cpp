#include "devtools_vfs_snapshot.h"
#include "process_inspector.h"
#include "process_profiler.h"

#include <iostream>
#include <stdexcept>
#include <memory>

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}
int main() {
    using namespace winand::devtools;
    using namespace winand::devtools_telemetry;
    using winand::Value;
    try {
        VfsPublisher publisher;
        auto payload = std::make_unique<VfsPayload>();
        payload->version = vfs_version;
        AppendMount(*payload, L"/system", L"C:\\WinAnd\\system");
        publisher.Publish(*payload);
        const auto pid = ::GetCurrentProcessId();
        ProcessInspector inspector(pid);
        auto data = ReadVfsSnapshot(::GetCurrentProcess(), pid);
        Check(data && data->count == 1 && std::wstring(data->mounts[0].guest) == L"/system", "Read VFS snapshot");
        AppendMount(*payload, L"/data/data", L"C:\\WinAnd\\data");
        publisher.Publish(*payload);
        data = ReadVfsSnapshot(::GetCurrentProcess(), pid);
        Check(data && data->count == 2, "Read updated VFS snapshot");
        Check(Value{inspector.Vfs()}.boolean({L"available"}) == true, "VFS inspector");
        const Value metrics{inspector.Metrics()};
        Check(metrics.number({L"pid"}) == double(pid) && metrics.number({L"userCpuMs"}).has_value(), "Process metrics");
        Check(!inspector.Modules().empty(), "PE module inspection");
        ProcessProfiler profile;
        profile.Start(pid, 100); profile.Tick(); ::Sleep(110); profile.Tick(); profile.Stop();
        const Value report{profile.Read(0, 16)};
        Check(report.number({L"totalSamples"}) == 2 && report.boolean({L"active"}) == false, "Profile capture and stop");
        const auto* samples = report.lookup({L"samples"});
        const auto* array = samples ? std::get_if<Value::Array>(&samples->data) : nullptr;
        Check(array && array->size() == 2 && (*array)[1].number({L"cpuPercentOfOneCore"}).has_value(), "CPU delta");
        std::cout << "Windows inspection tests passed\n";
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
