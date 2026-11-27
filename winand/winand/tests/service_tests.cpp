#include "test_process.h"

#include <iostream>

namespace {

using winand::test::Require;
using winand::test::Run;

void TestServiceLifecycle(const std::filesystem::path& cli, const std::filesystem::path& worker,
                          const std::filesystem::path& work) {
    // Arrange
    std::filesystem::create_directories(work);
    const auto log = work / L"service.log";
    const auto name = L"WinAndTest-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64());
    const auto added = Run(cli, {L"service", L"add", worker.wstring(), L"--name", name, L"--manual"}, log);
    Require(added.code == 0, "Cannot register fixture service. Run in an elevated test VM.");

    // Act
    const auto command = [&](const wchar_t* action, DWORD timeout = 35000) {
        return Run(cli, {L"service", action, name}, log, timeout);
    };
    bool passed = false;
    try {
        const auto started = command(L"start");
        const auto status = command(L"status");
        const auto restarted = command(L"restart", 70000);
        const auto stopped = command(L"stop");
        passed = started.code == 0 && status.code == 0 && status.output.starts_with("running") &&
            restarted.code == 0 && stopped.code == 0;
    } catch (...) {
        command(L"remove");
        throw;
    }
    const auto removed = command(L"remove");

    // Assert
    Require(passed && removed.code == 0, "SCM lifecycle failed");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc == 4, "Expected CLI, service worker, and fixture directory");
        TestServiceLifecycle(argv[1], argv[2], argv[3]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
