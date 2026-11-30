#pragma once
#include "capture_adapter.h"
#include "live_capture.h"

namespace winand::devtools {

class WorkbenchViewModel {
public:
    void OpenCapture(const std::filesystem::path& path);
    void Launch(const std::filesystem::path& path);
    bool Poll();
    bool Running() const noexcept { return live_.Running(); }
    void Select(int index) noexcept;
    const LaunchCapture& Capture() const noexcept { return capture_; }
    const std::wstring& Status() const noexcept { return status_; }
    std::wstring Pipeline() const;
    std::wstring SelectionDetails() const;

private:
    CaptureAdapter adapter_;
    LiveCapture live_;
    std::wstring executable_;
    LaunchCapture capture_;
    std::wstring status_ = L"Open a launch log to inspect startup diagnostics.";
    int selected_ = -1;
};

} // namespace winand::devtools
