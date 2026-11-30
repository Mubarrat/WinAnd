#include "live_capture.h"

#include <algorithm>
#include <stdexcept>
#include <memory>

namespace winand::devtools {
namespace {

struct HandleCloser {
    void operator()(HANDLE handle) const noexcept { ::CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, HandleCloser>;

struct AttributeList {
    AttributeList() {
        SIZE_T bytes = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage = std::make_unique<std::byte[]>(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
        if (!::InitializeProcThreadAttributeList(list, 1, 0, &bytes))
            throw std::runtime_error("Could not initialize launch handle inheritance.");
    }
    ~AttributeList() { ::DeleteProcThreadAttributeList(list); }

    std::unique_ptr<std::byte[]> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
};

} // namespace

LiveCapture::~LiveCapture() {
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
}

void LiveCapture::Launch(const std::filesystem::path& path) {
    if (running_) throw std::runtime_error("A launch is already running.");
    const auto executable = std::filesystem::absolute(path);
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!::CreatePipe(&read, &write, &security, 0))
        throw std::runtime_error("Could not create the diagnostics pipe.");
    Handle reader(read), writer(write);
    if (!::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0))
        throw std::runtime_error("Could not protect the diagnostics pipe.");
    const HANDLE null_handle = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                            &security, OPEN_EXISTING, 0, nullptr);
    if (null_handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not open NUL for launch input.");
    Handle input(null_handle);
    AttributeList attributes;
    HANDLE inherited[]{write, null_handle};
    if (!::UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherited, sizeof(inherited), nullptr, nullptr))
        throw std::runtime_error("Could not set the launch handle list.");

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = null_handle;
    startup.StartupInfo.hStdOutput = write;
    startup.StartupInfo.hStdError = write;
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION process{};
    auto command = L"\"" + executable.wstring() + L"\"";
    if (!::CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
                        executable.parent_path().c_str(), &startup.StartupInfo, &process)) {
        const auto error = ::GetLastError();
        throw std::runtime_error("Could not launch the executable (Windows error " + std::to_string(error) + ").");
    }

    ::CloseHandle(process.hThread);
    if (pipe_) ::CloseHandle(pipe_);
    if (process_) ::CloseHandle(process_);
    pipe_ = reader.release();
    process_ = process.hProcess;
    pid_ = process.dwProcessId;
    exit_code_ = 0;
    running_ = true;
    truncated_ = false;
    output_.clear();
}

bool LiveCapture::Poll() {
    if (!running_) return false;
    constexpr std::size_t limit = 8 * 1024 * 1024;
    constexpr DWORD budget = 64 * 1024;
    DWORD remaining = budget;
    bool changed = false;
    while (remaining) {
        DWORD available = 0;
        if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr) || !available) break;
        char buffer[4096];
        DWORD copied = 0;
        const auto count = (std::min)({available, remaining, static_cast<DWORD>(sizeof(buffer))});
        if (!::ReadFile(pipe_, buffer, count, &copied, nullptr) || !copied) break;
        remaining -= copied;
        const auto accepted = (std::min)(static_cast<std::size_t>(copied), limit - output_.size());
        output_.append(buffer, accepted);
        changed |= accepted != 0 || (!truncated_ && accepted != copied);
        truncated_ |= accepted != copied;
    }
    if (remaining && ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
        DWORD pending = 0;
        if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &pending, nullptr) || !pending) {
            ::GetExitCodeProcess(process_, &exit_code_);
            running_ = false;
            changed = true;
        }
    }
    return changed;
}

} // namespace winand::devtools
