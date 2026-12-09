#include "dap_transport.h"
#include "json.h"

#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <stdexcept>

using namespace winand;
using namespace winand::devtools;
namespace {
using Object = Value::Object;
Value Text(std::wstring_view text) { return Value{std::wstring(text)}; }
void Send(Object message) {
    if (!WriteFrame(INVALID_SOCKET, std::move(message))) throw std::runtime_error("Mock worker output failed");
}
void Check(bool result, const char* message) { if (!result) throw std::runtime_error(message); }
}
int main() {
    try {
        Check(_setmode(_fileno(stdin), _O_BINARY) != -1 && _setmode(_fileno(stdout), _O_BINARY) != -1, "Binary stdio");
        DapInput input(INVALID_SOCKET);
        std::string payload;
        double launch = 0;
        for (;;) {
            switch (input.Next(payload)) {
            case InputState::Waiting: ::Sleep(5); continue;
            case InputState::Ready: break;
            case InputState::End: return 0;
            default: return 1;
            }
            const auto request = JsonDeserializer::Deserialize(utf16(payload));
            const auto respond = [&](double id, std::wstring_view command, Object body = {}) {
                Send({{L"seq",Value{0.0}}, {L"type",Text(L"response")}, {L"request_seq",Value{id}},
                    {L"command",Text(command)}, {L"success",Value{true}}, {L"body",Value{std::move(body)}}});
            };
            const auto event = [&](std::wstring_view name, Object body = {}) {
                Send({{L"seq",Value{0.0}}, {L"type",Text(L"event")}, {L"event",Text(name)}, {L"body",Value{std::move(body)}}});
            };
            if (request.string({L"type"}) == L"response") {
                Check(launch > 0 && request.number({L"request_seq"}) == 77 && request.boolean({L"success"}) == true,
                    "Reverse request was not correctly translated");
                respond(launch,L"launch");
                event(L"process", {{L"systemProcessId",Value{double(::GetCurrentProcessId())}}, {L"name",Text(L"fixture")}});
                event(L"stopped", {{L"reason",Text(L"entry")},{L"threadId",Value{1.0}},{L"allThreadsStopped",Value{true}}});
                launch = 0;
                continue;
            }
            const auto id = request.number({L"seq"}).value();
            const auto command = request.string({L"command"}).value();
            if (command == L"initialize") {
                respond(id,command,{{L"supportsExceptionInfoRequest",Value{true}}});
                if (request.string({L"arguments", L"clientID"}) != L"omit-initialized")
                    event(L"initialized");
            } else if (command == L"launch") {
                Check(request.string({L"arguments",L"env",L"WINAND_ART_JDWP_CONNECT"}).value_or(L"").starts_with(L"127.0.0.1:"), "Replace stale endpoint with private listener");
                Check(request.string({L"arguments",L"env",L"WINAND_DEVTOOLS_INSPECT"}) == L"1", "Enable inspection");
                Check(request.string({L"arguments",L"env",L"OTHER"}) == L"yes", "Retain caller environment");
                Check(!request.lookup({L"arguments",L"sourceFileMap"}) && request.array_size({L"arguments",L"sourceMap"}) == 2, "Convert source map");
                launch = id;
                Send({{L"seq",Value{77.0}},{L"type",Text(L"request")},{L"command",Text(L"runInTerminal")},{L"arguments",Value{Object{}}}});
            } else if (command == L"threads") {
                respond(id, command, {{L"threads",Value{Value::Array{Value{Object{{L"id",Value{1.0}},{L"name",Text(L"LLDB fixture thread")}}}}}}});
            } else if (command == L"disconnect") { respond(id,command); return 0; }
            else respond(id,command);
        }
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
