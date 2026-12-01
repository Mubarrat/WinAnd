#pragma once

#include <winsock2.h>
#include <windows.h>
#include "value.h"
#include "dap_framing.h"

namespace winand::devtools {

struct TcpTransport {
    ~TcpTransport();
    bool Accept(unsigned short port);
    bool started = false;
    SOCKET listener = INVALID_SOCKET;
    SOCKET peer = INVALID_SOCKET;
};

class DapInput {
public:
    explicit DapInput(SOCKET socket) : socket_(socket) {}
    InputState Next(std::string& payload);
private:
    SOCKET socket_;
    HANDLE handle_ = ::GetStdHandle(STD_INPUT_HANDLE);
    bool pipe_ = ::GetFileType(handle_) == FILE_TYPE_PIPE;
    DapFraming framing_;
};

bool WriteFrame(SOCKET socket, Value::Object response);

} // namespace winand::devtools
