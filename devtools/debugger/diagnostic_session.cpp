#include "diagnostic_session.h"
#include "live_capture.h"
#include "json.h"

#include <algorithm>
#include <stdexcept>

namespace winand::devtools {
using Object = Value::Object;
namespace {
constexpr std::string_view diagnostic_prefix = "WINAND_DIAGNOSTIC ";

Value ParseDiagnostic(std::string_view line) {
    if (!line.starts_with(diagnostic_prefix)) return {};
    try {
        return winand::JsonDeserializer::Deserialize(winand::utf16(line.substr(diagnostic_prefix.size())));
    } catch (const std::runtime_error&) {
        return {};
    }
}

} // namespace

std::wstring FormatConsoleOutput(std::string_view output) {
    std::wstring formatted;
    while (!output.empty()) {
        const auto newline = output.find('\n');
        const auto length = newline == output.npos ? output.size() : newline + 1;
        const auto line = output.substr(0, length);
        output.remove_prefix(length);
        const auto record = ParseDiagnostic(line);
        const auto message = record.string({L"message"});
        if (record.number({L"protocolVersion"}) == 1 && message) {
            formatted += L"[WinAnd";
            if (const auto stage = record.string({L"stage"})) formatted += L" " + *stage;
            formatted += L"]";
            if (const auto module = record.string({L"module"})) formatted += L" " + *module + L":";
            formatted += L" " + *message;
            if (newline != line.npos) formatted += line.ends_with("\r\n") ? L"\r\n" : L"\n";
        } else {
            formatted += winand::decode_text(line);
        }
    }
    return formatted;
}

void DiagnosticSession::Start(uint32_t pid) {
    id_ = L"launch-" + std::to_wstring(pid) + L"-" + std::to_wstring(++launch_);
    events_.clear();
    first_failure_.reset();
    position_ = 0;
}

Object DiagnosticSession::Read(const winand::devtools::LiveCapture& live, std::size_t offset) {
    Ingest(live.Output());
    Value::Array page;
    const auto start = (std::min)(offset, events_.size());
    const auto end = (std::min)(start + 200, events_.size());
    page.assign(events_.begin() + start, events_.begin() + end);
    auto body = Summary(live);
    body.emplace(L"events", Value{std::move(page)});
    body.emplace(L"nextOffset", Value{static_cast<double>(end)});
    return body;
}

Object DiagnosticSession::Export(const winand::devtools::LiveCapture& live, const std::filesystem::path& path) {
    Ingest(live.Output());
    auto summary = Summary(live);
    auto capture = summary;
    capture.emplace(L"events", Value{events_});
    if (!winand::JsonSerializer::Save(path, Value{std::move(capture)}, winand::Encoding::Utf8))
        throw std::runtime_error("Could not write the diagnostic capture");
    return summary;
}

Object DiagnosticSession::Summary(const winand::devtools::LiveCapture& live) const {
    Object body{{L"protocolVersion", Value{1.0}}, {L"sessionId", Value{id_}},
                {L"firstFailure", first_failure_ ? events_[*first_failure_] : Value{nullptr}},
                {L"totalEvents", Value{static_cast<double>(events_.size())}},
                {L"running", Value{live.Running()}}, {L"truncated", Value{live.Truncated()}}};
    if (!live.Running()) body.emplace(L"exitCode", Value{static_cast<double>(live.ExitCode())});
    return body;
}

void DiagnosticSession::Ingest(std::string_view output) {
    for (auto end = output.find('\n', position_); end != output.npos;
         end = output.find('\n', position_)) {
        const auto line = output.substr(position_, end - position_);
        position_ = end + 1;
        auto record = ParseDiagnostic(line);
        auto* fields = std::get_if<Object>(&record.data);
        if (!fields || record.number({L"protocolVersion"}) != 1 ||
            !record.string({L"event"}) || !record.string({L"timestamp"})) continue;
        fields->insert_or_assign(L"sequence", Value{static_cast<double>(events_.size() + 1)});
        fields->insert_or_assign(L"sessionId", Value{id_});
        if (!first_failure_ && record.string({L"severity"}) == L"error")
            first_failure_ = events_.size();
        events_.push_back(std::move(record));
    }
}


} // namespace winand::devtools
