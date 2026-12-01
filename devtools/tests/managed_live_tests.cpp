#include "managed_session.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <deque>
#include <fstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace winand;
using namespace winand::devtools;
using namespace std::chrono_literals;
namespace {
using Object = Value::Object;
using Array = Value::Array;
void Check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
Value Text(std::wstring_view text) { return Value{std::wstring(text)}; }
Value Request(std::wstring_view command,Object args = {}) { return Value{Object{{L"command",Text(command)},{L"arguments",Value{std::move(args)}}}}; }
const Array& Items(const Value& value,const wchar_t* key) { return std::get<Array>(value.lookup({key})->data); }
class VirtualMachine {
public:
    VirtualMachine(const std::filesystem::path& java, const std::filesystem::path& classes,
                   unsigned short port, const std::string& main) {
        const auto agent = "-agentlib:jdwp=transport=dt_socket,server=n,suspend=y,address=127.0.0.1:" + std::to_string(port);
#ifdef _WIN32
        auto command = L"\"" + java.wstring() + L"\" -cp \"" + classes.wstring() + L"\" " +
            std::wstring(agent.begin(), agent.end()) + L" " + std::wstring(main.begin(), main.end());
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        Check(::CreateProcessW(java.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &info) != FALSE, "Launch Java fixture");
        process_ = info.hProcess; pid_ = info.dwProcessId; ::CloseHandle(info.hThread);
#else
        pid_ = ::fork();
        Check(pid_ >= 0, "Fork Java fixture");
        if (!pid_) { ::execl(java.c_str(), java.c_str(), "-cp", classes.c_str(), agent.c_str(), main.c_str(), nullptr); ::_exit(127); }
#endif
    }
    ~VirtualMachine() {
#ifdef _WIN32
        if (process_) { if (::WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) { ::TerminateProcess(process_, 1); ::WaitForSingleObject(process_, 5000); } ::CloseHandle(process_); }
#else
        if (pid_ > 0) { if (::waitpid(pid_, nullptr, WNOHANG) == 0) { ::kill(pid_, SIGKILL); ::waitpid(pid_, nullptr, 0); } }
#endif
    }
    VirtualMachine(const VirtualMachine&) = delete;
    VirtualMachine& operator=(const VirtualMachine&) = delete;
    unsigned long Pid() const { return static_cast<unsigned long>(pid_); }
    int Exit() {
#ifdef _WIN32
        Check(::WaitForSingleObject(process_, 10000) == WAIT_OBJECT_0, "Java fixture exit timeout");
        DWORD code = 0; Check(::GetExitCodeProcess(process_, &code) != FALSE, "Java exit status"); return static_cast<int>(code);
#else
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        for (;;) { int status = 0; const auto result = ::waitpid(pid_, &status, WNOHANG);
            if (result == pid_) { pid_ = 0; return WIFEXITED(status) ? WEXITSTATUS(status) : -1; }
            Check(result == 0 && std::chrono::steady_clock::now() < deadline, "Java fixture exit timeout"); std::this_thread::sleep_for(5ms); }
#endif
    }
private:
#ifdef _WIN32
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
#else
    pid_t pid_ = 0;
#endif
};


void Test(const std::filesystem::path& java,const std::filesystem::path& classes,const std::filesystem::path& source) {
    SessionIds ids; std::deque<Value> stops;
    ManagedSession managed(ids,[&](std::wstring_view name,Object body) {
        if (name == L"stopped") stops.emplace_back(std::move(body));
        if (name == L"output") std::wcerr << Value{body}.string({L"output"}).value_or(L"");
    });
    const auto root=std::filesystem::temp_directory_path()/("winand-managed-index-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    struct Cleanup { std::filesystem::path path; ~Cleanup(){std::error_code ec;std::filesystem::remove_all(path,ec);} } cleanup{root};
    std::ofstream(root/"class-1.java")<<"// WinAnd JADX reconstructed source\nclass Demo {}\n";
    const auto index=root/"index.tsv";
    std::ofstream(index)<<"WINAND_JADX_SOURCE_V1\nLDemo;\tclass-1.java\t8\t2\n";
    auto endpoint = managed.Prepare(Request(L"launch",{{L"stopOnEntry",Value{true}},
        {L"javaDecompiledIndex",Text(index.wstring())}}));
    const auto port = static_cast<unsigned short>(std::stoul(endpoint.substr(endpoint.find(L':')+1)));
    const auto breaks = managed.Request(Request(L"setBreakpoints",{{L"source",Value{Object{{L"path",Text(source.wstring())}}}},
        {L"breakpoints",Value{Array{Value{Object{{L"line",Value{8.0}}}}}}}}),false);
    Check(!Items(Value{breaks},L"breakpoints").front().boolean({L"verified"}).value_or(true),"Java source breakpoint initially pending");
    VirtualMachine vm(java,classes,port,"Demo");
    managed.ConfigurationDone();
    // A native stop must not attempt the reverse handshake or any JDWP RPC.
    for (int i=0;i<10;++i) { managed.Poll(vm.Pid(),true); std::this_thread::sleep_for(5ms); }
    Check(!managed.Connected(),"No JDWP handshake during a native stop");
    const auto wait = [&](std::wstring_view reason) {
        const auto end=std::chrono::steady_clock::now()+15s;
        while (stops.empty() && std::chrono::steady_clock::now()<end) { managed.Poll(vm.Pid(),false); std::this_thread::sleep_for(5ms); }
        Check(!stops.empty(),"Managed stop timeout");
        auto event=std::move(stops.front()); stops.pop_front();
        Check(event.string({L"reason"})==reason,"Managed stop reason");
        return event.number({L"threadId"}).value();
    };
    auto thread=wait(L"entry");
    Check(managed.Connected() && managed.Suspended(),"JDWP startup hold");
    const auto call = [&](std::wstring_view command,Object args = {}) { return Value{managed.Request(Request(command,std::move(args)),false)}; };
    const auto run = [&](std::wstring_view command) { call(command,{{L"threadId",Value{thread}}}); };
    bool rejected=false;
    try { managed.Request(Request(L"stackTrace",{{L"threadId",Value{thread}}}),true); } catch (const std::exception&) { rejected=true; }
    Check(rejected,"Reject Java stack inspection during native stop");
    run(L"continue"); thread=wait(L"breakpoint");
    const auto stack=call(L"stackTrace",{{L"threadId",Value{thread}}});
    const auto frame=Items(stack,L"stackFrames").front();
    Check(frame.number({L"line"})==8 && frame.string({L"source",L"path"}).has_value(),"Java source frame");
    const auto id=frame.number({L"id"}).value();
    Check(call(L"evaluate",{{L"frameId",Value{id}},{L"expression",Text(L"x")}}).string({L"result"})==L"1","Java hover");
    call(L"setBreakpoints",{{L"source",Value{Object{{L"path",Text(source.wstring())}}}},{L"breakpoints",Value{Array{}}}});
    const auto reconstructed=call(L"stackTrace",{{L"threadId",Value{thread}}});
    const auto generated=Items(reconstructed,L"stackFrames").front();
    const auto source_ref=generated.number({L"source",L"sourceReference"}).value_or(0);
    Check(source_ref>0 && generated.number({L"line"})==2,"JADX reconstructed source fallback");
    Check(call(L"source",{{L"sourceReference",Value{source_ref}}}).string({L"content"}).value_or(L"").starts_with(L"// WinAnd JADX"),"JADX read-only content");
    const auto rejected_break=call(L"setBreakpoints",{{L"source",Value{Object{{L"sourceReference",Value{source_ref}}}}},{L"breakpoints",Value{Array{Value{Object{{L"line",Value{2.0}}}}}}}});
    Check(!Items(rejected_break,L"breakpoints").front().boolean({L"verified"}).value_or(true),"No unverified reconstructed source breakpoints");
    run(L"stepIn"); thread=wait(L"step");
    const auto inner=call(L"stackTrace",{{L"threadId",Value{thread}}});
    Check(Items(inner,L"stackFrames").front().string({L"name"}).value_or(L"").find(L"inner")!=std::wstring::npos,"Java step in");
    run(L"stepOut"); thread=wait(L"step");
    run(L"next"); thread=wait(L"step");
    run(L"continue"); Check(vm.Exit()==0,"Java fixture exit");
    managed.Reset();
}
} // namespace
int main(int argc,char** argv) {
    try {
        Check(argc==4,"Usage: managed_live_tests JAVA CLASSES SOURCE");
        Test(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),std::filesystem::absolute(argv[3]));
        std::cout<<"Managed session reverse attach, native gate, Java source, evaluation and stepping passed\n";
        return 0;
    } catch (const std::exception& failure) { std::cerr<<failure.what()<<'\n'; return 1; }
}
