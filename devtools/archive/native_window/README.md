# Archived native window helpers

This directory preserves the Win32 window wrappers, typed message dispatch,
message loop, DWM theme handling, and DesktopWindowXamlSource adapter for reuse
in a separate project. Add the include directory and any required implementation
files to that project's target. The island adapter also requires Windows App SDK
and C++/WinRT projections. DevTools does not build these archived files.
