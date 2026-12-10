# Phase 2: ANGLE D3D11 GPU Presentation Implementation Plan
> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Render Android HWUI output through the selected Windows ANGLE D3D11 EGL backend and present its D3D resource through WinAnd's DirectComposition host without CPU pixel readback, while preserving software fallback and Phase 1 behavior.

**Architecture:** Keep WinAnd's existing D3D11 device and DirectComposition swap chain as presentation owner. First prove the guest Android EGL/GLES ABI can reach a pinned Windows ANGLE D3D11 runtime through a defined, testable bridge. Then implement the native-window/buffer and synchronization contract needed by real HWUI output, transfer only GPU resources or GPU-side copies to the host thread, and remove Bitmap pixel extraction from GPU mode. Preserve the existing software renderer for explicit software selection and initialization fallback.

**Tech Stack:** C++20 (framework target uses C++23), Windows x64, clang-cl, CMake/Ninja, D3D11, DXGI, DirectComposition, pinned ANGLE D3D11 EGL/GLES, Android 17 x86-64 ART/HWUI, CTest, DevTools DAP.

**Spec:** [Interactive Android input and GPU presentation](../../design/3-interactive-rendering-and-gpu-presentation.md)

## Global Constraints

- Phase 1 must be complete and its full CTest and Breezy interaction gates green before Phase 2 begins.
- Keep ANGLE architecture, version, dependency source, license, architecture, runtime DLL staging, and update behavior explicit. Do not add unpinned binaries or silently download an unverified package during ordinary configure.
- Keep Android guest ELF symbol resolution separate from Windows host DLL loading. Do not redirect guest EGL imports to arbitrary host exports without a complete ABI mapping.
- Do not enable GPU mode based only on ANGLE DLL load success. Require successful D3D11 device, EGL display/context/surface, Android native-window integration, HWUI render, and host presentation.
- GPU-mode production code must not call `Bitmap.getPixels`, map the produced surface to CPU, or memcpy pixels to CPU memory. Test-only D3D capture may read back only after normal presentation and must be identified as test instrumentation.
- Preserve existing D3D device/DirectComposition ownership and handle resize, minimize, device loss, pending frames, shutdown, and fallback without leaks or use-after-free.
- Keep software mode and startup initialization fallback operational. Rendering failure after GPU initialization must be surfaced rather than silently switching backends.

## Review Focus

1. Exact EGL/GLES ABI boundary between Android guest ELF libraries and Windows ANGLE; symbol/version compatibility and error reporting.
2. Pinned ANGLE dependency integrity, license notice, runtime staging, architecture, and clean configure/build behavior.
3. Native-window/buffer ownership, shared D3D resource format/size, producer-consumer synchronization, and fences/keyed mutex behavior.
4. No CPU readback in GPU-mode renderer path; instrumented counters and code-path tests.
5. Resize, rapid invalidation, minimized window, device removal/reset, initialization fallback, render failure, and shutdown while a frame is pending.
6. Breezy Weather first-frame and Phase 1 click gate in GPU and software modes, plus existing CTest suite.

---

## Task 1: Prove and pin the ANGLE guest-to-host graphics boundary

**Files:**
- Modify `winandsys/cmake` dependency setup or create a narrowly scoped ANGLE fetch/staging module
- Modify `winandsys/winand_runtime/CMakeLists.txt`
- Modify `winandsys/CMakeLists.txt` only for dependency configuration/install staging
- Add an ANGLE bridge contract header/source and focused test under `winandsys/winand_runtime/src` and `winandsys/winand_runtime/tests`
- Update `README.md`, `winand/SUPPORT.md`, `docs/ROADMAP.md`, `docs/design/3-interactive-rendering-and-gpu-presentation.md`, and `docs/design/README.md` only for capability/dependency status that changes

- [ ] **Step 1: Write failing contract tests** for guest EGL/GLES symbol resolution and host ANGLE initialization/error propagation using a minimal real D3D11 EGL pbuffer or equivalent backend smoke test. Verify the test calls the same guest-to-host boundary intended for HWUI, not an unrelated standalone ANGLE sample.
- [ ] **Step 2: Run focused contract test** using a new CTest name such as `winand_runtime.angle_bridge`; document any prerequisite ANGLE build/toolchain inputs in its failure output.
- [ ] **Step 3: Pin and stage ANGLE** with architecture/version/license metadata and clean runtime DLL staging. Keep dependency acquisition reproducible and reject unexpected version/architecture.
- [ ] **Step 4: Implement and test the guest EGL/GLES bridge**. If the guest ELF exports/imports cannot be mapped through the selected ANGLE entry points without an unsupported ABI assumption, stop this phase and revise the design rather than enabling the GPU backend.
- [ ] **Step 5: Run focused tests** on a clean configured build and verify software mode remains available when ANGLE is missing or its device initialization fails.

## Task 2: Implement Android native-window and GPU buffer production

**Files:**
- Modify `winandsys/winand_runtime/src/art_vm_startup.cpp` and `.h` for GPU runtime integration as required
- Add native-window/producer bridge implementation and interfaces under `winandsys/winand_runtime/src` and `winandsys/winand_runtime/include`
- Modify `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify `winandsys/winand_runtime/src/art_software_renderer.cpp` and `.h` to share renderer selection/lifecycle cleanly or add a GPU renderer beside it
- Modify relevant runtime test files and `winandsys/winand_runtime/CMakeLists.txt`

- [ ] **Step 1: Add failing tests** for native-window dimensions/format, buffer acquire/submit/release lifecycle, pending buffer cancellation, producer synchronization, and resource lifetime through resize and teardown.
- [ ] **Step 2: Run focused producer/renderer tests** and confirm the new cases fail against the existing detached ViewRoot/Bitmap path.
- [ ] **Step 3: Implement the minimal Android native-window and EGL surface path** so real HWUI produces buffers backed by ANGLE D3D11 resources. Preserve Choreographer-driven traversal from Phase 1 and retain software fallback selection.
- [ ] **Step 4: Add path counters/events** for selected backend, ANGLE/D3D11 device and surface, produced/presented frames, CPU maps/readbacks, and fallback reason. GPU mode must record zero CPU map/readback and zero Bitmap pixel extraction.
- [ ] **Step 5: Rebuild and rerun focused tests**, including initialization failures and explicit software mode.

## Task 3: Present GPU frames in DirectComposition

**Files:**
- Modify `winandsys/winand_framework/include/android_engine.h` only if a versioned engine callback is needed; preserve V1 compatibility or add a new explicitly versioned contract
- Modify `winandsys/winand_framework/include/framework_session.h`
- Modify `winandsys/winand_framework/src/framework_session.cpp`
- Modify `winandsys/winand_framework/src/native_host.cpp`
- Modify framework/runtime tests and their CMake registrations

- [ ] **Step 1: Add failing host presentation tests** for D3D resource handoff, no CPU upload on GPU frames, synchronization/acknowledgement, stale-size resource drop, and no worker wait on `Present(1)`.
- [ ] **Step 2: Run focused tests** and verify the current `UpdateSubresource` software route is identified as incompatible with the new GPU frame contract.
- [ ] **Step 3: Implement GPU resource handoff** into the host window thread and present through the existing DirectComposition visual tree. Use ANGLE's supported shared texture/resource synchronization contract or a GPU-side copy; do not map/read pixels.
- [ ] **Step 4: Exercise resize, minimize/restore, rapid frames, pending-frame shutdown, and device-loss behavior** with deterministic tests and structured failure events.
- [ ] **Step 5: Re-run focused framework/runtime tests** and inspect diagnostics showing GPU resource presentation without CPU upload.

## Task 4: Verify Breezy Weather GPU and fallback gates

**Files:**
- Modify `devtools/tests/dap_session_tests.cpp`
- Modify `devtools/CMakeLists.txt`
- Modify affected docs: `README.md`, `winand/SUPPORT.md`, `docs/ROADMAP.md`, `docs/design/3-interactive-rendering-and-gpu-presentation.md`, and `docs/design/README.md`

- [ ] **Step 1: Add failing GPU integration checks** that run the already-gated Breezy interaction scenario in `graphics.renderer=gpu`, require ANGLE D3D11 backend and real Android surface diagnostics, inspect zero-readback counters, capture test-only D3D frames before/after click, and verify the search screen appears.
- [ ] **Step 2: Add explicit software-mode and ANGLE-initialization-failure cases** to verify software baseline and fallback reason; add a post-initialization render failure case which must report failure rather than silently fallback.
- [ ] **Step 3: Run focused Breezy GPU/software tests** with isolated app data. Capture and report the first failure event for any failing runtime scenario.
- [ ] **Step 4: Fix the responsible boundary and rerun** until GPU and software interaction gates both pass, with identical Phase 1 click semantics.
- [ ] **Step 5: Update status docs** to mark only demonstrated GPU behavior as implemented and list remaining limitations precisely.

## Task 5: Verify the Phase 2 boundary

**Files:** no planned source changes; create a fix task first if verification finds a defect.

- [ ] **Step 1: Build:** `cmake --build --preset build-ninja-clang-debug`.
- [ ] **Step 2: Run the complete CTest suite:** `ctest --test-dir build/winand --output-on-failure`.
- [ ] **Step 3: Run Breezy Weather first-frame and interaction gates** in GPU mode and explicit software mode with isolated `WINAND_DATA`.
- [ ] **Step 4: Verify captured evidence** shows ANGLE D3D11, real Android HWUI output, zero production CPU maps/readbacks/Bitmap pixel extraction in GPU mode, and correct fallback/error behavior.
- [ ] **Step 5: Review the complete diff, dependency notices, runtime staging, and docs**; confirm Phase 1 behavior and prior user work are preserved.

## Execution Notes

The staged Android 17 x86-64 `libEGL.so`, `libEGL_angle.so`, `libGLESv2_angle.so`, `libhwui.so`, `libgui.so`, and `libnativewindow.so` do not by themselves bridge guest ELF calls to Windows ANGLE. The Windows host currently owns one D3D11 device and a DirectComposition swap chain, while the ART bridge explicitly selects software because a Win32-compatible EGL/GLES backend is unavailable. ANGLE direct D3D sharing has synchronization requirements; validate its exact resource contract in Task 1 before implementing Android producer integration.
