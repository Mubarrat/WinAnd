#pragma once
#include "launch_log.h"

namespace winand::devtools {

class CaptureAdapter {
public:
    std::wstring ReadText(const std::filesystem::path& path) const {
        return ReadLaunchLog(path);
    }

    LaunchCapture ReadEvents(const std::filesystem::path& path) const {
        return AnalyzeLaunchLog(ReadText(path));
    }
};

} // namespace winand::devtools
