# API placement rules

The facade is organized around the native first parameter, not merely the
function's return type or the DLL that exports it.

1. If the native API's first parameter is a handle represented by a facade,
   expose it as an instance method on that facade and omit that first parameter
   from the C++ parameter list. Use a concise C++ name that does not redundantly
   repeat the facade name. Example: native `ShowWindow(HWND, ...)` becomes
   `window->Show(...)`, and native `GetParent(HWND)` becomes
   `window->GetParent()`.
2. If the native API has no such first-parameter handle but is strongly related
   to a facade, expose it as a static method on that facade. Example:
   `FindWindowW(...)` becomes `Wnd::Find(...)`.
3. If the first parameter is a different facade type, place the method on that
   type. For example, `SelectObject(HDC, HGDIOBJ)` belongs on `DeviceContext`
   and can be named `Select`.
4. If no facade is a natural owner, place the API on a subsystem class such as
   `System`, `Memory`, `ModuleLoader`, `Com`, `Shell`, or `Network`.
5. Do not create redundant `Wnd::GetParent(Wnd*)` static overloads. The instance
   form is the canonical projection.

Every declaration carries both a C++ member name and its exact native export name. The native name—not the shortened C++ name—is used for `asm` symbol decoration.

The import byte count is the exact x86 stdcall stack size including the native
first parameter. For instance methods, that first parameter is represented by
`this`. Counts must be generated or checked against the SDK ABI; they must not
be guessed from source spelling alone.

## Handle representation caveat

The facade pointer is a zero-state pseudohandle representation. A native HWND
is not a live C++ object of type `Wnd`. Calling a non-static member through a
reinterpret-cast pointer is an ABI technique outside the normal C++ object
lifetime model. The compiler's actual x86/x64/ARM64 code generation must be
verified before this convention is treated as supported.
