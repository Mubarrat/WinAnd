#pragma once

#include "value.h"

#include <memory>
#include <cstdint>
#include <optional>
#include <vector>
#include <string>
#include <string_view>

namespace winand::devtools {

struct JdwpLocation {
    unsigned tag = 0;
    uint64_t type = 0, method = 0, index = 0;
};
struct JdwpFieldWatch { uint64_t type = 0, field = 0, object = 0; bool read = false, write = false, instance = false; };
struct JdwpEvent {
    unsigned kind = 0, policy = 0;
    uint32_t request = 0;
    uint64_t thread = 0;
    JdwpLocation location;
    std::wstring signature;
    uint64_t exception = 0;
    JdwpLocation catch_location;
};
class JdwpListener;
class JdwpSession {
public:
    explicit JdwpSession(unsigned short port);
    ~JdwpSession();
    Value::Object Version();
    uint32_t Exceptions(bool caught = false, bool uncaught = true);
    unsigned ChildCount(uint64_t object, unsigned tag);
    Value::Array ExpandObject(uint64_t object, unsigned tag, unsigned start = 0, unsigned count = 100);
    std::wstring ObjectSignature(uint64_t object);
    Value::Array Threads();
    Value::Array Stack(std::wstring_view thread);
    Value::Array Locals(uint64_t thread, uint64_t frame, uint64_t type, uint64_t method, uint64_t index);
    Value::Object SetLocal(uint64_t thread, uint64_t frame, uint64_t type, uint64_t method, uint64_t index, std::wstring_view name, std::wstring_view value);
    void Suspend();
    void Resume();
    void ResumeThread(uint64_t thread);
    void Dispose();
    std::vector<JdwpEvent> PollEvents();
    std::optional<std::string> TakeCompositePayload();
    uint32_t Step(uint64_t thread, unsigned depth, bool instruction = false);
    uint32_t Breakpoint(const JdwpLocation& location);
    std::vector<JdwpLocation> ResolveMethod(std::wstring_view signature, std::wstring_view name, std::wstring_view descriptor = {});
    std::optional<JdwpFieldWatch> FindFieldWatch(uint64_t object, std::wstring_view name);
    uint32_t WatchField(const JdwpFieldWatch& field, bool write);
    uint32_t ClassPrepare(std::wstring_view pattern);
    void Clear(unsigned kind, uint32_t request);
    std::vector<std::wstring> LoadedNestedClasses(std::wstring_view signature);
    std::vector<JdwpLocation> ResolveLine(std::wstring_view signature, unsigned line);
    std::string Command(unsigned set, unsigned command, std::string_view payload = {});
    Value::Object IdSizes() const;
    static uint64_t ParseId(std::wstring_view id);
    static std::wstring FormatId(uint64_t id);

private:
    friend class JdwpListener;
    struct Connection;
    explicit JdwpSession(std::unique_ptr<Connection> connection);
    void Initialize();
    std::unique_ptr<Connection> connection_;
};

class JdwpListener {
public:
    JdwpListener();
    ~JdwpListener();
    unsigned short Port() const;
    std::unique_ptr<JdwpSession> Poll(unsigned long expected_pid = 0);
private:
    struct State;
    std::unique_ptr<State> state_;
};

Value::Object ReadJdwpVersion(unsigned short port);

}
