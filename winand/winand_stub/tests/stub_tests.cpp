#include "test_process.h"

#include <iostream>

namespace {

using winand::test::Require;
using winand::test::Run;

void TestPackagedLaunch(const std::filesystem::path& cli, const std::filesystem::path& runtime,
                        const std::filesystem::path& work) {
    // Arrange
    std::filesystem::create_directories(work);
    const auto base = work / L"base.apk";
    const auto split = work / L"split.apk";
    const auto packaged = work / L"packaged.exe";
    const auto log = work / L"stub.log";
    std::ofstream(base, std::ios::binary) << "base";
    std::ofstream(split, std::ios::binary) << "split";
    const auto build = Run(cli, {L"app", L"build", base.wstring(), L"--package", split.wstring(),
                                 L"-o", packaged.wstring()}, log);
    Require(build.code == 0, "Cannot build packaged fixture");

    // Act
    const auto launch = Run(packaged, {L"--winandsys", runtime.wstring(), L"--guest"}, log);

    // Assert
    Require(launch.code == 42, "Packaged launch did not deliver original package bytes");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc == 4, "Expected CLI, runtime directory, and fixture directory");
        TestPackagedLaunch(argv[1], argv[2], argv[3]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
