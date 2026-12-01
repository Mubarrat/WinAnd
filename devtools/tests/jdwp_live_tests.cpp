#include "jdwp.h"
#include "jdwp_protocol.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace winand::devtools;
using namespace std::chrono_literals;
namespace wire = winand::devtools::jdwp;

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// Run an actual VM, with the debugger owning the listening socket. No fixed port.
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

std::unique_ptr<JdwpSession> Connect(JdwpListener& listener, const VirtualMachine& vm) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto session = listener.Poll(vm.Pid())) return session;
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("JDWP reverse connection timeout");
}

JdwpEvent Wait(JdwpSession& session, unsigned kind) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        for (const auto& event : session.PollEvents()) if (event.kind == kind) return event;
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("JDWP event timeout");
}

wire::Event::Item WaitTyped(wire::Protocol& protocol, unsigned kind) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto event = protocol.PollComposite())
            for (const auto& item : event->events) if (item.kind == kind) return item;
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("Typed JDWP event timeout");
}

uint64_t Id(const winand::Value& frame, const wchar_t* key) {
    return JdwpSession::ParseId(frame.string({key}).value());
}

void SourceStepping(const std::filesystem::path& java, const std::filesystem::path& classes) {
    JdwpListener listener;
    VirtualMachine vm(java, classes, listener.Port(), "Demo");
    auto session = Connect(listener, vm);
    Check(Wait(*session, 90).policy == 2, "VMStart suspension");
    const auto prepare = session->ClassPrepare(L"Demo"); session->Resume();
    Check(Wait(*session, 8).signature == L"LDemo;", "ClassPrepare");
    session->Clear(8, prepare);
    const auto locations = session->ResolveLine(L"LDemo;", 8);
    Check(!locations.empty(), "Resolve Java source line");
    const auto breakpoint = session->Breakpoint(locations.front()); session->Resume();
    const auto hit = Wait(*session, 2);
    Check(hit.request == breakpoint, "Java breakpoint event");
    const auto stack = session->Stack(JdwpSession::FormatId(hit.thread));
    Check(!stack.empty() && stack[0].string({L"name"}) == L"LDemo;.outer", "Java caller frame");
    const auto& frame = stack[0];
    const auto locals = session->Locals(hit.thread, Id(frame, L"id"), Id(frame, L"typeId"), Id(frame, L"methodId"), Id(frame, L"codeIndex"));
    Check(std::any_of(locals.begin(), locals.end(), [](const auto& local) { return local.string({L"name"}) == L"x" && local.string({L"value"}) == L"1"; }), "Java local x");
    const winand::Value changed{session->SetLocal(hit.thread, Id(frame,L"id"), Id(frame,L"typeId"), Id(frame,L"methodId"), Id(frame,L"codeIndex"), L"x", L"5")};
    Check(changed.string({L"value"}) == L"5", "Java primitive local mutation");
    bool rejected = false;
    try { session->SetLocal(hit.thread, Id(frame,L"id"), Id(frame,L"typeId"), Id(frame,L"methodId"), Id(frame,L"codeIndex"), L"x", L"2147483648"); }
    catch (const std::exception&) { rejected = true; }
    Check(rejected, "Java primitive overflow rejected");
    session->Clear(2, breakpoint);
    for (const auto& [depth, name] : {std::pair{0u, L"LDemo;.inner"}, {2u, L"LDemo;.outer"}, {1u, L"LDemo;.outer"}}) {
        const auto request = session->Step(hit.thread, depth); session->Resume();
        const auto step = Wait(*session, 1); Check(step.request == request, "Java step request ID");
        session->Clear(1, request);
        const auto frames = session->Stack(JdwpSession::FormatId(step.thread));
        Check(!frames.empty() && frames[0].string({L"name"}) == name && frames[0].number({L"line"}).value_or(0) > 0, "Java step frame and source line");
    }
    session->Resume(); session.reset(); Check(vm.Exit() == 0, "Java stepping fixture exit");
}

void ExceptionsAndObjects(const std::filesystem::path& java, const std::filesystem::path& classes) {
    JdwpListener listener;
    VirtualMachine vm(java, classes, listener.Port(), "ExceptionDemo");
    auto session = Connect(listener, vm);
    wire::Protocol protocol(*session);
    Check(protocol.Call<wire::VirtualMachine::Version>().major > 0, "Typed JDWP Version");
    Check(!protocol.Call<wire::VirtualMachine::AllThreads>().threads.empty(), "Typed JDWP AllThreads");
    (void)protocol.Call<wire::VirtualMachine::CapabilitiesNew>();
    const auto entry = WaitTyped(protocol, 90);
    Check(std::get<wire::Event::Thread>(entry.data).thread.value != 0, "Typed VMStart");
    const auto exception = protocol.Call<wire::EventRequest::Set>({4, 2, {{wire::ModException{{0}, false, true}}}}).request;
    const auto prepare = session->ClassPrepare(L"ExceptionDemo"); session->Resume();
    Check(Wait(*session, 8).signature == L"LExceptionDemo;", "Exception fixture prepare"); session->Clear(8, prepare);
    const auto method = session->ResolveMethod(L"LExceptionDemo;", L"test", L"()V");
    Check(method.size() == 1 && session->ResolveMethod(L"LExceptionDemo;", L"test", L"(I)V").empty(), "Method breakpoint descriptor matching");
    const auto method_bp = session->Breakpoint(method.front()); session->Resume();
    Check(Wait(*session,2).request == method_bp, "Java method entry breakpoint"); session->Clear(2,method_bp);
    const auto locations = session->ResolveLine(L"LExceptionDemo;", 9);
    Check(!locations.empty(), "Exception fixture source line");
    const auto breakpoint = session->Breakpoint(locations.front()); session->Resume();
    const auto hit = Wait(*session, 2); Check(hit.request == breakpoint, "Exception fixture breakpoint");
    const auto typed_stack = protocol.Call<wire::ThreadReference::Frames>({{hit.thread}, 0, -1});
    Check(!typed_stack.frames.empty(), "Typed Java stack");
    const auto& location = typed_stack.frames[0].location;
    Check(!protocol.Call<wire::ReferenceType::Methods>({location.type}).methods.empty(), "Typed Methods");
    Check(!protocol.Call<wire::Method::LineTable>({location.type, location.method}).lines.empty(), "Typed LineTable");
    const auto stack = session->Stack(JdwpSession::FormatId(hit.thread)); const auto& frame = stack.at(0);
    const auto locals = session->Locals(hit.thread, Id(frame, L"id"), Id(frame, L"typeId"), Id(frame, L"methodId"), Id(frame, L"codeIndex"));
    const auto local = [&](std::wstring_view name) -> const winand::Value& {
        for (const auto& value : locals) if (value.string({L"name"}) == name) return value;
        throw std::runtime_error("Missing Java local");
    };
    const auto expand = [&](std::wstring_view name) { const auto& value = local(name);
        return session->ExpandObject(Id(value, L"objectId"), static_cast<unsigned>(value.number({L"objectTag"}).value())); };
    const auto fields = expand(L"item");
    const auto has = [&](const wchar_t* name, const wchar_t* expected) { return std::any_of(fields.begin(), fields.end(), [&](const auto& value) { return value.string({L"name"}) == name && value.string({L"value"}) == expected; }); };
    Check(has(L"number", L"42") && has(L"inherited", L"17") && has(L"text", L"\"hello\""), "Object and inherited fields");
    const auto array = expand(L"numbers"), objects = expand(L"items");
    Check(array.size() == 3 && array[1].string({L"value"}) == L"5", "Primitive array expansion");
    Check(objects.size() == 2 && objects[0].string({L"objectId"}).has_value() && objects[1].string({L"value"}) == L"null", "Reference array expansion");
    const auto typed_array = protocol.Call<wire::ArrayReference::GetValues>({{Id(local(L"numbers"), L"objectId")}, 0, 3});
    Check(typed_array.values.values.size() == 3 && std::get<wire::Int>(typed_array.values.values[1].value) == 5, "Typed array values");
    const auto field = session->FindFieldWatch(Id(local(L"item"), L"objectId"), L"number");
    Check(field && field->read && field->write, "Java instance field watch capability");
    const auto read = session->WatchField(*field,false), write = session->WatchField(*field,true);
    session->Clear(2, breakpoint); session->Resume();
    Check(Wait(*session,20).request == read,"Java field access event"); session->Clear(20,read); session->Resume();
    Check(Wait(*session,21).request == write,"Java field modification event"); session->Clear(21,write); session->Resume();
    const auto stopped = WaitTyped(protocol, 4);
    const auto data = std::get<wire::Event::Exception>(stopped.data);
    Check(stopped.request == exception && !data.catchLocation.type.value &&
        session->ObjectSignature(data.exception.object.value) == L"Ljava/lang/IllegalStateException;", "Only uncaught Java exception stops");
    session->Resume(); session.reset(); Check(vm.Exit() != 0, "Uncaught exception fixture exit");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        Check(argc == 3, "Usage: jdwp_live_tests java classes");
        const std::filesystem::path java(argv[1]), classes(argv[2]);
        SourceStepping(java, classes);
        ExceptionsAndObjects(java, classes);
        std::cout << "JDWP reverse attach, source stepping, typed commands, objects, arrays, method/field breakpoints and uncaught exceptions passed.\n";
        return 0;
    } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; return 1; }
}
