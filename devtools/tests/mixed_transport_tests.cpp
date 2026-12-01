#include "console_output.h"
#include "jdwp_run_state.h"
#include "session_ids.h"
#include <iostream>
#include <thread>

using namespace winand::devtools;
namespace {
void Check(bool value) { if (!value) throw std::runtime_error("Mixed transport regression"); }
}
int main() {
    try {
        ConsoleOutput output;
        const ConsoleOutput::Format format = [](std::wstring_view input) -> std::optional<std::wstring> {
            if (input == L"{valid}") return L"[WinAnd] ART starting";
            return {};
        };
        Check(output.Append(L"ordinary prompt",format) == L"ordinary prompt");
        Check(output.Append(L"\nWINAND_DIAG",format) == L"\n");
        Check(output.Append(L"NOSTIC {va",format).empty());
        Check(output.Append(L"lid}\r\nafter\n",format) == L"[WinAnd] ART starting\nafter\n");
        Check(output.Append(L"WINAND_DIAGNOSTIC bad\n",format) == L"WINAND_DIAGNOSTIC bad\n");
        Check(output.Append(L"WIN",format).empty() && output.Flush() == L"WIN");
        Check(output.Append(L"prefix WINAND_DIAGNOSTIC {valid}\n",format) == L"prefix WINAND_DIAGNOSTIC {valid}\n");
        JdwpRunState state;
        JdwpRunScope scope(state);
        state.native_stopped = true;
        JdwpDeadline deadline(std::chrono::milliseconds(20));
        std::thread resume([&] { std::this_thread::sleep_for(std::chrono::milliseconds(80)); state.native_stopped = false; });
        deadline.Check(); resume.join(); // a native stop is not a failed Java RPC
        state.cancelled = true;
        bool cancelled = false;
        try { deadline.Check(); } catch (const JdwpTransportError&) { cancelled = true; }
        Check(cancelled);
        SessionIds ids;
        Check(SessionIds::IsManaged(ids.Allocate()) && !SessionIds::IsManaged(ids.Native(IdKind::Thread,1)));
        std::cout << "Mixed transport tests passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
