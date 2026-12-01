#include "process_inspector.h"
#include "process_profiler.h"
#include "json.h"
#include "encoding.h"

#include <iostream>
#include <stdexcept>
#include <cwchar>
#include <cerrno>
#include <algorithm>

namespace {
unsigned long Number(const wchar_t* text, unsigned long minimum, unsigned long maximum) {
    wchar_t* end = nullptr; errno = 0;
    if (!text || !*text || *text < L'0' || *text > L'9') throw std::runtime_error("Invalid numeric argument");
    const auto value = std::wcstoul(text,&end,10);
    if (errno || *end || value < minimum || value > maximum) throw std::runtime_error("Numeric argument out of range");
    return value;
}
void Print(const winand::Value& value) {
    std::cout << winand::encode_text(winand::JsonSerializer::Serialize(value, 0),winand::Encoding::Utf8) << '\n';
}
}
int wmain(int argc, wchar_t** argv) {
    using namespace winand::devtools;
    using winand::Value;
    try {
        if (argc == 3 && std::wstring_view(argv[1]) == L"app") { Print(Value{InspectPackage(argv[2])}); return 0; }
        if (argc < 3) throw std::runtime_error("Usage: winand_devtools_inspect <process|windows|modules|vfs> PID | vfs-list PID GUEST_PATH | app EXE | profile|ip-profile PID SECONDS [INTERVAL_MS]");
        const auto pid = static_cast<DWORD>(Number(argv[2],1,MAXDWORD));
        const std::wstring_view command(argv[1]);
        if ((command == L"profile" || command == L"ip-profile") && (argc == 4 || argc == 5)) {
            const auto duration = Number(argv[3],1,3600), interval = argc == 5 ? Number(argv[4],100,60000) : 500;
            ProcessProfiler profile; profile.Start(pid,interval,command == L"ip-profile");
            const auto until = ::GetTickCount64() + uint64_t(duration)*1000;
            size_t offset = 0;
            while (true) {
                profile.Tick();
                auto page = profile.Read(offset,16);
                const Value value{page};
                const auto next = static_cast<size_t>(value.number({L"nextOffset"}).value_or(double(offset)));
                if (next != offset || !profile.Active()) { Print(value); offset = next; }
                if (!profile.Active() || ::GetTickCount64() >= until) break;
                ::Sleep((std::min)(interval,100UL));
            }
            return 0;
        }
        if (command == L"vfs-list" && argc == 4) { ProcessInspector process(pid); Print(Value{process.VfsDirectory(argv[3])}); return 0; }
        if (argc != 3) throw std::runtime_error("Unexpected arguments");
        ProcessInspector process(pid);
        if (command == L"process") Print(Value{Value::Object{{L"application",Value{process.Application()}},{L"metrics",Value{process.Metrics()}}}});
        else if (command == L"windows") Print(Value{process.Windows()});
        else if (command == L"modules") Print(Value{process.Modules()});
        else if (command == L"vfs") Print(Value{process.Vfs()});
        else throw std::runtime_error("Unknown inspection command");
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
