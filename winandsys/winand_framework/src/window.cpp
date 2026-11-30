#include "window.h"

namespace winand::framework {

void CWnd::Show(int command) const noexcept {
    ShowWindow(handle, command);
}

LRESULT CWnd::SendMessage(UINT message, WPARAM word, LPARAM data) const noexcept {
    return ::SendMessage(handle, message, word, data);
}

} // namespace winand::framework
