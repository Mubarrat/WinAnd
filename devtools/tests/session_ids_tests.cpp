#include "dap_ids.h"
#include <iostream>

using namespace winand;
using namespace winand::devtools;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
Value Text(const wchar_t* text) { return Value{std::wstring(text)}; }
}
int main() {
    try {
        SessionIds ids;
        const auto java = ids.Allocate();
        const auto thread = ids.Native(IdKind::Thread,1);
        const auto frame = ids.Native(IdKind::Frame,1);
        const auto variable = ids.Native(IdKind::Variable,1);
        Check(java != thread && thread != frame && frame != variable, "Separate backend and reference namespaces");
        Check(ids.Native(IdKind::Thread,1) == thread && ids.Raw(IdKind::Frame,frame) == 1,"Stable LLDB handles");
        const auto zero_frame = ids.Native(IdKind::Frame,0);
        Check(zero_frame && ids.Raw(IdKind::Frame,zero_frame) == 0 && ids.Native(IdKind::Variable,0) == 0,"Zero frame vs leaf variable");
        Value::Object event{{L"type",Text(L"event")},{L"event",Text(L"stopped")},{L"body",Value{Value::Object{{L"threadId",Value{1.0}}}}}};
        RemapNativeMessage(event,ids);
        Check(Value{event}.number({L"body",L"threadId"}) == thread,"Native event identity");
        Value::Object request{{L"arguments",Value{Value::Object{{L"frameId",Value{frame}},{L"expression",Text(L"a")}}}}};
        RemapNativeRequest(request,ids);
        Check(Value{request}.number({L"arguments",L"frameId"}) == 1,"Reverse native frame identity");
        ids.InvalidateFrames();
        Check(ids.Raw(IdKind::Thread,thread) == 1,"Thread remains valid");
        bool expired = false;
        try { ids.Raw(IdKind::Frame,frame); } catch (const std::exception&) { expired = true; }
        Check(expired && ids.Native(IdKind::Frame,1) != frame,"Do not recycle stopped frame references");
        std::cout << "WinAnd mixed session IDs passed\n";
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
