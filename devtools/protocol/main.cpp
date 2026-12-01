#include "dap_transport.h"
#include "lldb_session.h"

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fcntl.h>
#include <io.h>
#include <string_view>
#include <iterator>

int wmain(int argc, wchar_t** argv) {
    using namespace winand::devtools;
    if (argc == 2 && std::wstring_view(argv[1]) == L"--version") {
        std::puts("winand-devtools-adapter protocol=4");
        return 0;
    }
    bool tcp = false;
    unsigned short port = 0;
    std::filesystem::path lldb;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--tcp" && !tcp && i+1 < argc) {
            wchar_t* end = nullptr;
            const auto* input = argv[++i];
            const auto parsed = std::wcstoul(input, &end, 10);
            if (!*input || *input < L'0' || *input > L'9' || *end || parsed > 65535) return 2;
            port = static_cast<unsigned short>(parsed); tcp = true;
        // Internal regression fixture override. No IDE setting or PATH lookup.
        } else if (arg == L"--lldb" && lldb.empty() && i+1 < argc) lldb = argv[++i];
        else {
            std::fputs("Usage: winand_devtools_adapter [--tcp PORT] | --version\n", stderr);
            return 2;
        }
    }
    if (lldb.empty()) {
        wchar_t executable[32768];
        const auto length = ::GetModuleFileNameW(nullptr,executable,static_cast<DWORD>(std::size(executable)));
        if (!length || length >= std::size(executable)) { std::fputs("Cannot locate WinAnd DevTools\n",stderr); return 1; }
        lldb = std::filesystem::path(std::wstring_view(executable,length)).parent_path()/L"llvm"/L"bin"/L"lldb-dap.exe";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(lldb,ec)) {
            std::fputs("WinAnd's private LLDB is missing. Build winand_devtools_adapter (includes dependency staging).\n",stderr);
            return 1;
        }
    }
    TcpTransport transport;
    if (tcp && !transport.Accept(port)) return 1;
    if (!tcp && (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)) return 1;
    return RunLldbSession(transport.peer, lldb);
}
