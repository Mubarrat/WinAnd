#include "dap_adapter.h"
#include "dap_transport.h"
#include "debug_session.h"

#include <cstdio>
#include <fcntl.h>
#include <io.h>

namespace winand::devtools {

int DapAdapter::Run(bool tcp, unsigned short port) {
    TcpTransport transport;
    if (tcp && !transport.Accept(port)) {
        std::fputs("Could not establish the loopback DAP transport.\n", stderr);
        return 1;
    }
    if (!tcp && (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
                 _setmode(_fileno(stdout), _O_BINARY) == -1)) return 1;
    return RunDebugSession(transport.peer);
}

} // namespace winand::devtools
