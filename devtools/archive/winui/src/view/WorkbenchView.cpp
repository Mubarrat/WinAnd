#include "WorkbenchView.h"
#include "WorkbenchMarkup.h"

#include <winrt/Microsoft.UI.Xaml.Markup.h>

namespace winrt::WinAnd::DevTools::implementation {

WorkbenchView::WorkbenchView() {
    namespace xaml = Microsoft::UI::Xaml;
    navigation_ = xaml::Markup::XamlReader::Load(WorkbenchMarkup).as<xaml::Controls::NavigationView>();
    Content(navigation_);
}

} // namespace winrt::WinAnd::DevTools::implementation
