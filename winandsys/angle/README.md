# WinAnd ANGLE runtime pin

- vcpkg baseline: `646d19f53fe177ba92ed0d4364fe88209dc15b82`
- vcpkg ANGLE port: `chromium_7258#3`
- ANGLE source commit: `d9fc4a372074b1079c193c422fc4a180e79b6636`
- ANGLE source archive SHA-512: `483f29b6eaac5c657a3aeb238e5da48b9dd92aaa0b5eb3b4f95ebd771360cea84249ef6870dac9e1fc3b6f6c8686fa46a7a45a89a912f9b4fc258575065a28c7`
- Supported package triplet: `x64-windows`

This is an opt-in runtime dependency. Install the pinned package from this directory
with vcpkg, then configure WinAnd with `-DWINAND_ANGLE_PACKAGE_ROOT=<installed-root>`.
CMake does not fetch ANGLE. The package's `libEGL.dll`, `libGLESv2.dll`, its
configuration-specific zlib DLL (`libzd.dll` in Debug, `libz.dll` in Release),
and copyright notice are staged beside `winand_art_bridge.dll` under `angle/`.
The dependency currently supports EGL/D3D11 probes only; it does not enable GPU
renderer selection or indicate that Android HWUI is connected.
