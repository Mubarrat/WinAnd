#pragma once

#include <winsock2.h>
#include <filesystem>

namespace winand::devtools {

// LLDB is a private worker of the WinAnd DAP endpoint, not an IDE extension.
int RunLldbSession(SOCKET socket, const std::filesystem::path& executable);

} // namespace winand::devtools
