#pragma once

#include <windows.h>
#include <filesystem>
#include <string>

namespace winand::devtools {

class LiveCapture {
public:
    LiveCapture() = default;
    LiveCapture(const LiveCapture&) = delete;
    LiveCapture& operator=(const LiveCapture&) = delete;
    ~LiveCapture();

    void Launch(const std::filesystem::path& path);
    bool Poll();
    bool Running() const noexcept { return running_; }
    bool Truncated() const noexcept { return truncated_; }
    DWORD Pid() const noexcept { return pid_; }
    DWORD ExitCode() const noexcept { return exit_code_; }
    const std::string& Output() const noexcept { return output_; }

private:
    HANDLE process_ = nullptr;
    HANDLE pipe_ = nullptr;
    DWORD pid_ = 0;
    DWORD exit_code_ = 0;
    bool running_ = false;
    bool truncated_ = false;
    std::string output_;
};

} // namespace winand::devtools
