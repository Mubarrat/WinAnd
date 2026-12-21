# C++ facade names and native export names

Every imported declaration records two independent names:

- **C++ name**: concise, idiomatic member name exposed by `cw32`.
- **Native name**: exact exported Windows symbol used by `WIN32_SYM`.

The declaration macros take both explicitly:

```cpp
DECLARE_METHOD(BOOL, Show, ShowWindow, 8, (INT command))
DECLARE_STATIC_METHOD(Wnd*, Find, FindWindowW, 8, (const WCHAR* className, const WCHAR* windowName))
```

The first declaration is called as `window->Show(command)` but imports
`ShowWindow`. The second is called as `Wnd::Find(className, windowName)` but
imports `FindWindowW`. On x86, the decoration uses the native name and the
stack-byte count, including the implicit handle argument for instance methods.

## Examples across facades

| Facade call | Native export |
|---|---|
| `window->Show(5)` | `ShowWindow` |
| `window->GetRect(&rect)` | `GetWindowRect` |
| `window->SetText(text)` | `SetWindowTextW` |
| `window->GetParent()` | `GetParent` |
| `Wnd::Find(className, title)` | `FindWindowW` |
| `dc->GetCaps(index)` | `GetDeviceCaps` |
| `dc->Select(object)` | `SelectObject` |
| `process->GetId()` | `GetProcessId` |
| `thread->GetId()` | `GetThreadId` |
| `file->GetSize()` | `GetFileSize` / `GetFileSizeEx` |
| `key->Open(...)` | `RegOpenKeyExW` |
| `key->QueryValue(...)` | `RegQueryValueExW` |
| `socket->Receive(...)` | `recv` |
| `socket->Close()` | `closesocket` |

Names may be overloaded when native variants have distinct signatures. The
projection should not expose a redundant native prefix or character-width
suffix when the facade and C++ type system already communicate that context.
The native spelling must never be altered for linking.
