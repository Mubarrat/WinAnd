# Coverage tooling

`scan-sdk-headers.cmake` inventories the headers shipped by a selected Windows
SDK (`um`, `shared`, `ucrt`, and `winrt`). It deliberately does not claim to
extract every API declaration. A header inventory is a prerequisite for a
real declaration-level coverage audit, not proof of API completeness.

Run it from a build directory:

```text
cmake -DCW32_SDK_INCLUDE_DIR="C:/Program Files (x86)/Windows Kits/10/Include/<version>" -P ../tools/scan-sdk-headers.cmake
```

The generated list is written under `coverage/` in the current binary directory.
