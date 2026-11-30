# WinAnd Developer Tools

Developer Tools is an optional native Windows application with a standalone
CMake build. The C++20 starter window displays the process ID. Launch diagnostics
and the HTTP adapter are planned.

From an x64 Visual Studio Developer Command Prompt with CMake and Ninja:

```powershell
cmake -S devtools -B devtools/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build devtools/build
.\devtools\build\WinAnd.DevTools.exe
```

The commands run from the repository root. Developer Tools is built and
distributed separately from WinAndSys.
