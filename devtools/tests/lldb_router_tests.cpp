#include "lldb_router.h"
#include "dap_framing.h"

#include <iostream>
#include <stdexcept>

using namespace winand::devtools;
namespace {
void Check(bool condition) { if (!condition) throw std::runtime_error("LLDB router regression"); }
template<class F> void Reject(F f) {
    try { f(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected invalid sequence to fail");
}
}
int main() {
    try {
        LldbRouter router;
        Check(router.Next() == 1);
        const auto reverse = router.Reverse(77);
        Check(reverse == 2 && router.Next() == 3);
        const auto second = router.Reverse(78);
        Check(router.Reply(second) == 78 && router.Reply(reverse) == 77);
        Reject([&] { router.Reply(reverse); });
        Reject([] { LldbRouter::Sequence(-1); });
        Reject([] { LldbRouter::Sequence(2.5); });
        Reject([] { LldbRouter::Sequence(4294967296.0); });
        for (unsigned i = 0; i < 256; ++i) router.Reverse(i);
        Reject([&] { router.Reverse(1000); });
        const std::string large(DapFraming::max_payload + 1024, 'x');
        const auto frame = DapFraming::Encode(large);
        DapFraming framing(DapFraming::max_output), default_framing;
        std::string payload;
        for (size_t offset = 0; offset < frame.size(); offset += 4096) {
            Check(framing.Append(std::string_view(frame).substr(offset, 4096)));
            const auto state = framing.Next(payload);
            Check(state == (offset+4096 >= frame.size() ? InputState::Ready : InputState::Waiting));
        }
        Check(payload == large && framing.Empty());
        Check(default_framing.Append(std::string_view(frame).substr(0, 4096)));
        Check(default_framing.Next(payload) == InputState::Invalid);
        std::cout << "LLDB router tests passed\n";
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
