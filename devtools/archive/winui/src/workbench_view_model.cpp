#include "workbench_view_model.h"
#include "encoding.h"

namespace winand::devtools {

void WorkbenchViewModel::OpenCapture(const std::filesystem::path& path) {
    if (live_.Running()) throw std::runtime_error("Wait for the active launch to exit before opening a capture.");
    auto capture = adapter_.ReadEvents(path);
    auto title = path.filename().wstring();
    capture_ = std::move(capture);
    status_ = std::move(title);
    selected_ = capture_.first_failure ? static_cast<int>(*capture_.first_failure) : -1;
}

void WorkbenchViewModel::Launch(const std::filesystem::path& path) {
    auto executable = path.filename().wstring();
    live_.Launch(path);
    executable_ = std::move(executable);
    capture_ = {};
    selected_ = -1;
    status_ = executable_ + L" \u00B7 PID " + std::to_wstring(live_.Pid()) + L" \u00B7 Running";
}

bool WorkbenchViewModel::Poll() {
    if (!live_.Poll()) return false;
    std::string_view bytes = live_.Output();
    if (live_.Running()) {
        const auto last = bytes.find_last_of('\n');
        bytes = last == bytes.npos ? std::string_view{} : bytes.substr(0, last + 1);
    }
    capture_ = AnalyzeLaunchLog(winand::decode_text(bytes));
    Select(selected_);
    status_ = executable_ + L" \u00B7 PID " + std::to_wstring(live_.Pid()) +
        (live_.Running() ? L" \u00B7 Running" : L" \u00B7 Exit code " + std::to_wstring(live_.ExitCode()));
    if (live_.Truncated()) status_ += L" \u00B7 Output limit reached";
    return true;
}

void WorkbenchViewModel::Select(int index) noexcept {
    selected_ = index >= 0 && static_cast<std::size_t>(index) < capture_.events.size() ? index : -1;
}

std::wstring WorkbenchViewModel::Pipeline() const {
    std::wstring summary = L"Launch pipeline";
    for (auto stage : {L"ELF loading", L"ART initialization", L"Framework binding", L"Activity launch"}) {
        bool observed = false;
        for (const auto& event : capture_.events) {
            if (event.stage == stage) { observed = true; break; }
        }
        summary += L"\n";
        summary += stage;
        summary += observed ? L"  \u00B7  Observed" : L"  \u00B7  No record";
    }
    return summary;
}

std::wstring WorkbenchViewModel::SelectionDetails() const {
    if (selected_ < 0) return L"Select an event to read its full message.";
    const auto& event = capture_.events[selected_];
    auto details = L"Source line " + std::to_wstring(event.line) + L"\n";
    if (!event.stage.empty()) { details += event.stage; details += L"\n"; }
    details += L"\n";
    details += event.message;
    return details;
}

} // namespace winand::devtools
