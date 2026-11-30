#include "launch_log.h"

#include <fstream>

using namespace winand::devtools;

namespace {

bool ReadNormalizesLineEndings(const std::filesystem::path& directory) {
    // Arrange
    const auto path = directory / "launch-log-test.stderr";
    {
        std::ofstream fixture(path, std::ios::binary);
        if (!(fixture << "ART startup\nFailed\r\n")) return false;
    }

    // Act
    const auto text = ReadLaunchLog(path);
    std::filesystem::remove(path);

    // Assert
    return text == L"ART startup\r\nFailed\r\n";
}

bool CapturePreservesLineNumbersAndFirstFailure() {
    // Arrange
    constexpr auto text = L"ART probe: calling JNI_CreateJavaVM\r\n\r\n"
        L"  ART JNI_CreateJavaVM returned -1.\nUnresolved ELF symbols (1):\n";

    // Act
    const auto capture = AnalyzeLaunchLog(text);

    // Assert
    return capture.events.size() == 3 && capture.first_failure == 1 &&
        capture.events[0].line == 1 && !capture.events[0].failure &&
        capture.events[1].line == 3 && capture.events[1].failure &&
        capture.events[1].stage == L"ART initialization" &&
        capture.events[2].line == 4 && capture.events[2].failure &&
        !AnalyzeLaunchLog(L" \t\r\n").first_failure;
}

} // namespace

int main() {
    return ReadNormalizesLineEndings(std::filesystem::current_path()) &&
        CapturePreservesLineNumbersAndFirstFailure() ? 0 : 1;
}
