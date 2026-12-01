#pragma once

#include "value.h"

#include <memory>

namespace winand::devtools {

class JdwpSession {
public:
    explicit JdwpSession(unsigned short port);
    ~JdwpSession();
    Value::Object Version();
    Value::Array Threads();
    Value::Array Stack(std::wstring_view thread);
    void Suspend();
    void Resume();

private:
    struct Connection;
    std::unique_ptr<Connection> connection_;
};

Value::Object ReadJdwpVersion(unsigned short port);

}
