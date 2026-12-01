#pragma once

namespace winand::devtools {

class DapAdapter {
public:
    int Run(bool tcp = false, unsigned short port = 0);
};

} // namespace winand::devtools
