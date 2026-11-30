#pragma once

#include "WorkbenchView.g.h"
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace winrt::WinAnd::DevTools::implementation {

struct WorkbenchView : WorkbenchViewT<WorkbenchView> {
    WorkbenchView();
    Microsoft::UI::Xaml::Controls::NavigationView Navigation() const noexcept {
        return navigation_;
    }

private:
    Microsoft::UI::Xaml::Controls::NavigationView navigation_{nullptr};
};

} // namespace winrt::WinAnd::DevTools::implementation
