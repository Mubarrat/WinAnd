# cw32

`cw32` is an experimental C++23 projection of Windows APIs. It uses typed,
zero-state handle facades and places imported functions on the facade that
matches the native first handle parameter.

It is a corrected,
expanded seed. It includes representative
User32, Kernel32, GDI, Advapi32, Shell32, Shlwapi, OLE32, Comctl32, DWM, and
Winsock declarations. Many documented Windows API families are still absent.

## Basic use

```cpp
#include <cw32.h>

using namespace cw32;

void Example(Wnd* window)
{
	RECT client{};
	window->GetClientRect(&client);
	window->Show(5);

	Wnd* parent = window->GetParent();
	(void)parent;

	Wnd* desktop = Wnd::GetDesktop();
	(void)desktop;
}
```

There is no `Wnd::GetParent(window)` overload. If the native API's first
parameter is an HWND, it is projected as an instance method. If there is no
HWND first parameter but the API is closely related to windows, it is a static
method on `Wnd`.

## C++ names and native export names

Facade methods use concise C++ names; the imported Windows export name is stored separately in each declaration. For example, `Wnd::Show` imports the native `ShowWindow`, `Wnd::GetRect` imports `GetWindowRect`, and `Wnd::GetParent` imports `GetParent`. This separation also applies to other facades: `RegistryKey::Open` imports `RegOpenKeyExW`, `Process::GetId` imports `GetProcessId`, and `DeviceContext::GetCaps` imports `GetDeviceCaps`. The native spelling is retained for symbol decoration and ABI auditing.

## API placement

See [`docs/api-placement.md`](docs/api-placement.md). The rule applies to
other facades too: HDC-first APIs are `DeviceContext` instance methods,
HKEY-first APIs are `RegistryKey` instance methods, and SOCKET-first APIs are
`Socket` instance methods. APIs with no first-parameter handle live as static
methods on their most relevant facade or subsystem class.

## Object model: COM and private COM-style interfaces

The original COM framework has been restored in [`include/com.h`](include/com.h).
It is SDK-header-independent and includes interface chains, `Implement`,
`com_ptr`, weak references, host lifetime policies, aggregation, tear-offs,
class factories, and construction helpers. The lower-level declarations are in
[`include/com/abi.h`](include/com/abi.h).

The same object techniques are available without the Windows COM ABI through
[`include/com/core.h`](include/com/core.h), including `cw32::nt` aliases for
private subsystem interfaces. Those interfaces use type keys and `IObject`,
not GUIDs or `IUnknown`. See [`docs/com-model.md`](docs/com-model.md) for
examples, constraints, and cross-module identity considerations.

## ABI limitation

The facade pointer is a pseudohandle, not a live C++ object. Calling a
non-static member function through a pointer reinterpreted from a native handle
is outside the ordinary C++ object-lifetime model. It relies on compiler ABI
behavior. The `WIN32_SYM` x86 decoration convention is retained, and the byte
count includes the native first parameter (represented by `this` for instance
methods).

An isolated `clang-cl` assembly probe verifies the intended member-call
first-argument convention on x86, x64, and ARM64. On x86 it emits the expected
stdcall-decorated import and passes the facade `this` pointer on the stack;
x64 and ARM64 use their platform register conventions and an undecorated
import name. This probe does not validate every wrapper, signature, stack-byte
count, or runtime behavior. See `tests/abi/`.

## Build

```text
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang-cl
cmake --build build
ctest --test-dir build --output-on-failure
cmake --build build --target cw32_check_public_headers
```

The public headers do not include Windows SDK headers. The installed SDK is a
reference/input for validation and inventory only.

To inventory headers from the selected SDK, pass its `Include/<version>`
directory:

```text
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang-cl \
	-DCW32_SDK_INCLUDE_DIR="C:/Program Files (x86)/Windows Kits/10/Include/<version>"
cmake --build build --target cw32_sdk_header_inventory
```

This is a header inventory, not a declaration-level coverage audit. See
[`docs/scope.md`](docs/scope.md) and [`coverage/api-families.csv`](coverage/api-families.csv).

## Official references

- [Win32 API reference](https://learn.microsoft.com/windows/win32/api)
- [Windows API index](https://learn.microsoft.com/windows/win32/apiindex/windows-api-list)
- [Windows SDK header guidance](https://learn.microsoft.com/windows/win32/winprog/using-the-windows-headers)
- [Microsoft Win32 Metadata](https://github.com/microsoft/win32metadata)
- [Microsoft.Windows.SDK.Win32Metadata NuGet package](https://www.nuget.org/packages/Microsoft.Windows.SDK.Win32Metadata/)

Microsoft Win32 Metadata is the broadest practical machine-readable starting
point for a generated projection. Its stated goal is broad API coverage; it is
not an immutable guarantee that every Windows API, optional component,
undocumented export, or future SDK declaration is present.
