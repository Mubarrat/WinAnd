#include "test_process.h"

#include <iostream>

namespace {
using winand::test::Require;
using winand::test::Run;
namespace fs = std::filesystem;

struct Fixture {
    fs::path path;
    ~Fixture() {
        std::error_code ignored;
        const auto deadline = GetTickCount64() + 7000;
        do {
            fs::remove_all(path, ignored);
            if (!ignored) return;
            Sleep(100);
        } while (GetTickCount64() < deadline);
    }
};

void TestServices(const fs::path& cli, const fs::path& worker, const fs::path& broker,
                  const fs::path& base) {
    const Fixture fixture{base / std::to_wstring(GetCurrentProcessId())};
    const auto one = fixture.path / L"one";
    const auto two = fixture.path / L"two";
    for (const auto& runtime : {one, two}) {
        fs::create_directories(runtime / L"bin");
        fs::copy_file(broker, runtime / L"bin" / L"winandsys.exe");
    }

    const auto command = [&](const fs::path& runtime, std::vector<std::wstring> args) {
        args.insert(args.begin(), {L"service", L"--runtime", runtime.wstring()});
        const auto result = Run(cli, args, fixture.path / L"service.log");
        Require(result.code == 0, result.output.c_str());
        return result.output;
    };
    const auto wait_for = [&](const fs::path& runtime, const std::wstring& name, const char* state) {
        const auto deadline = GetTickCount64() + 10000;
        do {
            if (command(runtime, {L"status", name}).find(state) != std::string::npos)
                return;
            Sleep(100);
        } while (GetTickCount64() < deadline);
        Require(false, "Service state did not converge");
    };

    command(one, {L"add", worker.wstring(), L"--name", L"shared"});
    auto isolated_list = command(two, {L"list", L"--json"});
    const auto last_content = isolated_list.find_last_not_of("\r\n");
    if (last_content != std::string::npos) isolated_list.resize(last_content + 1);
    if (isolated_list != "{\"services\":[]}")
        throw std::runtime_error("Unexpected service list for isolated runtime: " + isolated_list);
    command(two, {L"add", worker.wstring(), L"--name", L"shared", L"--manual"});
    wait_for(one, L"shared", "\tstopped");
    command(one, {L"add", worker.wstring(), L"--name", L"trigger", L"--manual"});
    command(one, {L"start", L"trigger"});
    wait_for(one, L"shared", "\trunning");
    wait_for(two, L"shared", "\tstopped");
    command(two, {L"start", L"shared"});
    wait_for(two, L"shared", "\trunning");
    command(one, {L"remove", L"trigger"});
    // Neither fixture worker opens Binder. Services alone must keep the broker alive.
    Sleep(6000);
    wait_for(one, L"shared", "\trunning");
    wait_for(two, L"shared", "\trunning");
    command(one, {L"stop", L"shared"});
    wait_for(one, L"shared", "\tstopped");
    wait_for(two, L"shared", "\trunning");
    command(one, {L"remove", L"shared"});
    command(two, {L"stop", L"shared"});
    wait_for(two, L"shared", "\tstopped");
    command(two, {L"remove", L"shared"});
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc == 5, "Expected CLI, worker, broker and fixture directory");
        TestServices(argv[1], argv[2], argv[3], argv[4]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
