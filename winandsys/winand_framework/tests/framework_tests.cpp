#include "framework_session.h"
#include "../src/work_queue.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {

enum class QueueEvent { Move, Key, Button, Text };

struct QueueRecord {
    QueueEvent event;
    int value;
};

void TestBoundedCoalescingQueue() {
    winand::framework::BoundedCoalescingQueue<QueueRecord> queue(3);
    const auto is_move = [](const QueueRecord& record) { return record.event == QueueEvent::Move; };
    if (!queue.Push({QueueEvent::Key, 1}, is_move) ||
        !queue.Push({QueueEvent::Move, 10}, is_move) ||
        !queue.Push({QueueEvent::Move, 20}, is_move) ||
        queue.size() != 2) {
        throw std::runtime_error("consecutive pointer moves were not coalesced");
    }
    if (!queue.Push({QueueEvent::Button, 1}, is_move) ||
        queue.Push({QueueEvent::Text, 2}, is_move)) {
        throw std::runtime_error("bounded input queue accepted an item beyond capacity");
    }
    const auto records = queue.TakeAll();
    if (records.size() != 3 || records[0].event != QueueEvent::Key || records[0].value != 1 ||
        records[1].event != QueueEvent::Move || records[1].value != 20 ||
        records[2].event != QueueEvent::Button) {
        throw std::runtime_error("coalescing changed the order of non-move input events");
    }
}

void TestPendingFrameRequestCoalescing() {
    winand::framework::PendingFrameRequest request;
    if (request.Consume())
        throw std::runtime_error("an idle frame request was reported as pending");
    request.Request();
    request.Request();
    if (!request.Consume() || request.Consume())
        throw std::runtime_error("frame requests were not coalesced into one wakeup");
    request.Request();
    if (!request.Consume())
        throw std::runtime_error("a later invalidation was lost after consuming a frame request");
}

void RunQueueTests() {
    TestBoundedCoalescingQueue();
    TestPendingFrameRequestCoalescing();
}

void TestStartupFailure(const std::filesystem::path& folder) {
    const WinAndPackageV1 package{L"base.apk", "base", 4};
    const WinAndGuestV1 guest{L"fixture.exe", folder.c_str(), 1, &package, 0, nullptr};
    winand::framework::Session session;
    std::wstring error;
    const auto result = session.Start(guest, error);
    if (result != ERROR_NOT_SUPPORTED || error.find(L"ART framework bridge") == error.npos)
        throw std::runtime_error("framework should report a missing ART bridge");
}

bool TestEngineWake(const std::filesystem::path& folder) {
    const auto bridge = folder / L"winand_art_bridge.dll";
    HMODULE module = LoadLibraryExW(bridge.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) return false;
    using GetWakeCount = LONG (WINAPI*)();
    const auto get_wake_count = reinterpret_cast<GetWakeCount>(
        GetProcAddress(module, "WinAndTestGetWakeCountV1"));
    if (!get_wake_count) {
        FreeLibrary(module);
        return false;
    }

    const WinAndPackageV1 package{L"wake-test.apk", "wake", 4};
    const WinAndGuestV1 guest{L"fixture.exe", folder.c_str(), 1, &package, 0, nullptr};
    winand::framework::Session session;
    std::wstring error;
    const auto result = session.Start(guest, error);
    if (result) {
        std::wcerr << error << L'\n';
        FreeLibrary(module);
        return false;
    }
    std::thread wake_thread([&] { session.Wake(); });
    wake_thread.join();
    const bool worker_woke = get_wake_count() == 1;
    session.Wake();
    const bool host_woke = get_wake_count() == 2;
    session.Stop();
    FreeLibrary(module);
    return worker_woke && host_woke;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if ((argc == 3 || argc == 5) && std::wstring_view(argv[1]) == L"--direct") {
        const WinAndPackageV1 package{L"direct-test.apk", "test", 4};
        const WinAndGuestV1 guest{argv[0], argv[2], 1, &package, argc - 3, argv + 3, nullptr};
        winand::framework::Session session;
        std::wstring error;
        const int status = session.RunWindow(guest, error);
        if (status == 43) return 0;
        std::wcerr << error << L" (" << status << L")\n";
        return 1;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--wake")
        return TestEngineWake(argv[2]) ? 0 : 1;
    if (argc != 2)
        return 1;

    const std::filesystem::path folder(argv[1]);
    try {
        RunQueueTests();
        TestStartupFailure(folder);
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
