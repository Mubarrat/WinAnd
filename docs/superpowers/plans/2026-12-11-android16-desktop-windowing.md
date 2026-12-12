# Android 16 Desktop Windowing Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:executing-plans` to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make WinAnd present Android tasks as independently managed desktop windows, with Android-owned task/window/input/surface state, while apps continue to run as native x86-64 Windows processes without a VM.

**Architecture:** Extend the per-runtime `winandsys.exe` broker into the authoritative display/task/window service. Keep ART and app Activities in their current per-app processes, and add a desktop host that owns task HWNDs, the taskbar controls, and DirectComposition visuals. Carry bounded control and input records through documented shared Sections, private-namespace Events, and short mutex-protected queue updates; share GPU resources directly and retain a software path.

**Tech Stack:** C++23, Windows x64, Win32, private namespaces, file-mapping Sections, Events, mutexes, Binder/AIDL Parcel, D3D11, DXGI, DirectComposition, ANGLE EGL, CMake, CTest, DevTools DAP.

**Spec:** `docs/design/4-android16-desktop-windowing.md`

This plan implements the desktop windowing shell only. It does not build an
Android launcher, app drawer, Overview/recents UI, or replacement navigation UI;
apps continue to launch through WinAnd and Windows shell surfaces remain
available.

## Global Constraints

- Android 16 desktop behavior is the semantic target; transaction and Parcel compatibility is pinned to the exact staged Android 17 framework revision.
- Support only the currently implemented x86-64 Android native ABI; do not introduce a VM or claim same-user process separation is an Android security sandbox.
- Keep app processes and ART instances separate; tasks remain distinct from processes and obey Android launch modes and multi-instance policy.
- Use bounded shared Sections, private-namespace Events, and documented synchronization; do not use raw `NtAlpc*`, busy waiting, or a lock-free ring buffer.
- Reject malformed, stale, out-of-range, or unauthorized records after copying them into broker-owned memory; never trust guest pointers or offsets.
- Preserve package formats and launch contracts. Keep software rendering available and never claim GPU presentation while copying pixels through CPU memory.
- Keep the complete Windows Debug CTest suite green and retain Breezy first-frame, search-click, Activity transition, and changed-frame checks at each milestone boundary.
- Do not create branches or commit changes unless explicitly requested. Preserve all user changes in the active checkout.

## Review Focus

- Concurrent Binder/input producers and a client exiting while a record or mutex is in use: add overlap, timeout, abandoned-mutex, and process-death tests in Tasks 2 and 3.
- A malformed, stale, duplicated, or oversized shared-memory record: add validation and sequence-replay tests in Task 3.
- Resize, DPI change, display move, minimize, and restore while an Activity is drawing: add software integration assertions in Tasks 4–6.
- Multiple tasks for one package with `singleTask`/`singleInstance` and app multi-instance disabled: add launch-policy integration cases in Task 2.
- ANGLE initialization failure, device removal, or unsupported shared texture format: add GPU fallback and zero-readback assertions in Task 7.

---

### Task 1: Restore the Breezy frame-loop baseline

**Files:**
- Modify: `winandsys/winand_runtime/src/art_software_renderer.cpp`
- Modify: `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify: `winandsys/winand_runtime/src/art_vm_startup.cpp`
- Modify: `winandsys/winand_runtime/src/art_input_dispatcher.cpp`
- Modify: `winandsys/winand_framework/src/native_host.cpp`
- Modify: `winandsys/winandsys/src/binder/broker.cpp`
- Modify: `winandsys/winandsys/include/winand/binder/parcel.hpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_surface_composer.cpp`
- Modify: `winandsys/winandsys/include/winand/binder/services/surface_composer.hpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_activity_task_manager.cpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_window_manager.cpp`
- Modify: `winandsys/winandsys/tests/runtime_namespace_tests.cpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_window_session.cpp`
- Test: existing `winand_devtools.art_interaction` DAP scenario and related tests in `devtools/tests/dap_session_tests.cpp`

**Interfaces:**
- Consumes: existing `WinAndAndroidEngineV2` wake callback and Android 17 ViewRoot/WindowSession boundary.
- Produces: a Breezy location-search click that completes a newer `Choreographer.doFrame` and presents a changed software frame. This restores the tested fallback baseline; native `InputChannel` and attached SurfaceControl/BLAST support remain later work.

- [x] Reproduce the CTest failure and inspect captured DAP and host/VSync traces. Root cause: the host frame worker and Looper wake worker shared a condition variable with different predicates, while frame request/ack paths used `notify_one()`; the unrelated waiter could consume the wake. The VSync source also sent unsolicited events and ignored request-to-tick scheduling.
- [x] Change the SurfaceComposer channel regression test to prove no unsolicited VSync arrives and each `requestNextVsync` produces exactly one valid event with advancing sequence/timestamps.
- [x] Implement per-connection pending VSync requests in the broker and route Android 17 `IDisplayEventConnection.requestNextVsync` to that connection. Bound socket waits and honor worker stop requests.
- [x] Keep the existing DAP gate requiring a changed software-frame fingerprint and a newer post-input `doFrame` sequence/timestamp. It passed three consecutive focused runs after the host wake fix.
- [x] Rebuild with `cmake --build --preset build-ninja-clang-debug`; run `art_interaction` three times and `art_first_frame`.
- [x] Run `ctest --test-dir build/winand -C Debug --output-on-failure`; all 54 tests pass.
- [ ] Implement normal Android `InputChannel` and attached ViewRoot/SurfaceControl dispatch. The current green gate still exercises the detached software fallback, so this remains required before claiming Phase 1 complete.

### Task 2: Add Android-owned desktop task and window state

**Files:**
- Create: `winandsys/winandsys/include/winand/desktop_state.hpp`
- Create: `winandsys/winandsys/src/desktop/desktop_state.cpp`
- Modify: `winandsys/winandsys/src/binder/broker.cpp`
- Modify: `winandsys/winandsys/tests/runtime_namespace_tests.cpp`

**Interfaces:**
- Produces `DesktopState::CreateTask`, `DesktopState::UpdateWindow`, `DesktopState::SetFocusedTask`, `DesktopState::RemoveClient`, and validated display/task/window snapshots for later tasks.
- Every task has stable task/display/client IDs, package and Activity-stack identity, window bounds, mode, z-order, focus/visibility state, and a monotonically increasing generation. A task is not a process.

The existing `GLOB_RECURSE CONFIGURE_DEPENDS` source and header registration in
`winandsys/winandsys/CMakeLists.txt` picks up the new implementation files;
there is no target-registration edit to make.

- [x] Add regression coverage for independent tasks, freeform/focus/visibility transitions, stale generations, launch and multi-instance reuse, client cleanup, and invalid IDs/display/bounds.
- [x] Run `cmake --build --preset build-ninja-clang-debug --target winandsys_tests` and `ctest --test-dir build/winand -C Debug -R winandsys.binder_services --output-on-failure`; the first build failed at link time on the missing state methods, then the focused test passed after implementation.
- [x] Implement broker-owned C++ state with validation for IDs, bounds, the currently supported display, launch policy, and legal generation-checked transitions.
- [x] Keep Binder parsing separate from state transitions; the model stores owned values only.
- [x] Run the focused test and full CTest suite; all 54 tests pass. Update the design and roadmap with the tested partial state.
- [x] No CMake edit was needed: `GLOB_RECURSE CONFIGURE_DEPENDS` detects and registers the added source/header automatically.

### Task 3: Extend Section/Event IPC for desktop state and input

**Files:**
- Create: `winandsys/winandsys/include/winand/desktop_transport.hpp`
- Create: `winandsys/winandsys/src/desktop/desktop_transport.cpp`
- Modify: `winandsys/winandsys/src/binder/broker.cpp`
- Modify: `winandsys/winandsys/include/winand/runtime_namespace.h`
- Test: `winandsys/winandsys/tests/runtime_namespace_tests.cpp`
- Modify: `winandsys/winandsys/CMakeLists.txt`

**Interfaces:**
- Produces versioned bounded `DesktopRequestRecord` and `DesktopEventRecord` records and one per-client Section/Event/mutex channel for state changes and input delivery.
- The sender owns each request record until acknowledged; queue metadata is changed under a short mutex hold; Events only wake waiters. The receiver copies a record into private memory before validation and releases the slot only after the copy.

- [x] Add cross-process tests for ordered key/button delivery, coalesced mouse movement, queue-full backpressure, concurrent client requests, malformed length, stale sequence, abandoned mutex, and client exit while waiting. The malformed/stale cases exercise the production record validators; the remaining cases use separate processes and the real Section/Event channel.
- [ ] Verify these tests fail against the current request/reply-only transport. The channel tests were wired after the implementation existed, so a preimplementation red run was not captured.
- [x] Implement per-client generation-bound Sections and Events in the existing private namespace. Named mutexes protect queue metadata and bounded record copies; finite waits and deterministic cleanup are used, with no spinning. Both peers require read/write mapping because each direction shares head/tail and sequence metadata under the mutex.
- [x] Add broker request routing, retain a response when the event queue is full, and wake the broker when the client frees event capacity.
- [x] Run `winandsys.binder_services`, `winandsys.desktop_transport`, and `winandsys.runtime_namespace`; all three pass. The full Debug CTest suite passes 55/55, including Breezy first-frame and interaction.
- [ ] Wire Android framework launch/window/input Binder transactions to the model and channel; the new protocol is tested in isolation and the missing-task rejection route is tested, but app task creation/input dispatch is not implemented.

### Task 4: Route Android task/window Binder contracts through broker state

**Files:**
- Modify: `winandsys/winandsys/include/winand/binder/services/activity_task_manager.hpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_activity_task_manager.cpp`
- Modify: `winandsys/winandsys/include/winand/binder/services/window_manager.hpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_window_manager.cpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_window_session.cpp`
- Modify: `winandsys/winandsys/src/binder/broker.cpp`
- Test: `winandsys/winandsys/tests/runtime_namespace_tests.cpp`

**Interfaces:**
- Consumes: `DesktopState` operations from Task 2 and per-client event delivery from Task 3.
- Produces supported Android 17 AIDL/Parcel handlers for launch, task/window identity, display configuration, focus, bounds, resize, reorder, visibility, minimize/restore, and close. Unsupported transaction codes return explicit failures.

- [ ] Add tests for each implemented transaction, malformed and truncated Parcel input, wrong client ownership, launch-mode behavior, and state round-trips.
- [ ] Verify tests fail with the current stateless `BuiltinActivityTaskManager` and screen-sized `BuiltinWindowSession` replies.
- [ ] Implement only AOSP transaction layouts verified against `F:\LargeSourceCode\AOSP` and the staged Android 17 framework; record the source revision beside test fixtures.
- [ ] Ensure same-process Activity transitions update Android task/stack state instead of relying on a single reused native Window workaround.
- [ ] Run Binder-focused tests and full CTest.

### Task 5: Implement a continuous software surface and Android input path

**Files:**
- Modify: `winandsys/winandsys/src/binder/services/builtin_window_session.cpp`
- Modify: `winandsys/winandsys/src/binder/services/builtin_surface_composer.cpp`
- Modify: `winandsys/winandsys/include/winand/binder/services/surface_composer.hpp`
- Modify: `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify: `winandsys/winand_runtime/src/art_input_dispatcher.cpp`
- Modify: `winandsys/winand_runtime/src/art_software_renderer.cpp`
- Modify: `winandsys/winand_runtime/src/art_vm_startup.cpp`
- Modify: `winandsys/winand_framework/include/android_engine.h`
- Modify: `winandsys/winand_framework/src/native_host.cpp`
- Test: `devtools/tests/dap_session_tests.cpp`, `winandsys/winandsys/tests/runtime_namespace_tests.cpp`, and `winandsys/winand_runtime/tests/art_input_mapping_tests.cpp`

**Interfaces:**
- Consumes: broker task/window identity, bounded event delivery, and Android WindowSession transactions from Tasks 2–4.
- Produces: a versioned task-aware engine callback (preserving V1 callers), Android `InputChannel` dispatch through ViewRoot input stages, and a bounded software frame buffer per task; the host never blocks the Android UI thread on `Present`.

- [ ] Add tests for pointer down/move/up, wheel, key down/up, UTF-16/IME commit, focus transfer, pointer capture loss/cancel, resize, and input delivery to the selected task.
- [ ] Add a DevTools multi-frame check that verifies each invalidation advances the frame and that post-click Choreographer `doFrame` advances.
- [ ] Implement the software shared-frame path and full Android input route; retain the direct DecorView dispatch only behind an explicit compatibility fallback setting.
- [ ] Verify the Breezy first-frame/search-click/changed-frame gates and full CTest before enabling multi-window shell behavior.

### Task 6: Add the multi-window desktop host and shell controls

**Files:**
- Create: `winandsys/winand_desktop/CMakeLists.txt`
- Create: `winandsys/winand_desktop/src/desktop_host.cpp`
- Create: `winandsys/winand_desktop/src/task_window.cpp`
- Create: `winandsys/winand_desktop/src/taskbar.cpp`
- Create: `winandsys/winand_desktop/tests/desktop_host_tests.cpp`
- Modify: `winandsys/CMakeLists.txt`
- Modify: `winandsys/winand_framework/src/native_host.cpp`
- Modify: `winandsys/winand_framework/CMakeLists.txt`
- Modify: `winandsys/CMakeLists.txt` install targets

**Interfaces:**
- Consumes: broker task snapshots/events, per-task software frame buffers, and task/window operations from Tasks 2–5.
- Produces: one HWND and DirectComposition visual per Android task, a taskbar with activation/close controls, and native move/resize/maximize/minimize/restore actions reflected back into Android state.

- [ ] Add a standalone `winand_desktop_tests` CMake target and host tests for independent HWND/task identity, focus ordering, resize bounds, close behavior, and broker/client disconnect cleanup.
- [ ] Verify tests fail before host implementation.
- [ ] Implement host startup, broker attachment, window lifetime, taskbar controls, and restart handling; ensure system close maps to Android task/window lifecycle rather than only destroying a Win32 HWND.
- [ ] Run multi-task DevTools integration with two distinct app tasks and verify that resizing or closing one does not mutate the other.
- [ ] Run the full CTest suite and the Breezy regression gates.

### Task 7: Add independent desktop settings, displays, tiling, and persistence

**Files:**
- Modify: `winandsys/winand_runtime/src/app_config.h`
- Modify: `winandsys/winand_runtime/src/app_config.cpp`
- Modify: `winandsys/winand_runtime/tests/app_config_tests.cpp`
- Modify: `winandsys/winandsys/src/desktop/desktop_state.cpp`
- Modify: `winandsys/winand_desktop/src/desktop_host.cpp`
- Modify: `winandsys/winand_desktop/src/taskbar.cpp`
- Test: `winandsys/winandsys/tests/desktop_state_tests.cpp` and `winandsys/winand_desktop/tests/desktop_host_tests.cpp`

**Interfaces:**
- Produces independent validated settings for fullscreen/freeform/desktop mode, shell, tiling, multiple desktops, multi-display, input route, surface transport, renderer, scale, and persistence.
- User/display settings are separate from per-app renderer/process settings. Persisted records contain stable IDs and bounds only; invalid or removed displays fall back to a valid display without losing task identity.

- [ ] Add parse/validation tests for each independent option, invalid combinations, defaults, inheritance, and preservation when JSONC settings are saved.
- [ ] Add state tests for display enumeration, cross-display moves, desktop switching, tiling on/off, and restart restore of bounds/focus.
- [ ] Implement config loading and behavior gating so unsupported combinations fail clearly instead of silently selecting a fake mode.
- [ ] Verify multi-display behavior with a virtual display test seam and run full CTest.

### Task 8: Present ANGLE/D3D11 task surfaces without CPU readback

**Files:**
- Modify: `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify: `winandsys/winand_runtime/src/angle_egl_bridge.cpp`
- Modify: `winandsys/winand_runtime/src/art_software_renderer.cpp`
- Modify: `winandsys/winand_desktop/src/task_window.cpp`
- Modify: `winandsys/winand_desktop/src/desktop_host.cpp`
- Modify: `winandsys/CMakeLists.txt` ANGLE staging and install rules
- Test: `winandsys/winand_runtime/tests/guest_angle_egl_tests.cpp` and DevTools frame diagnostics

**Interfaces:**
- Consumes: Android buffer producer/WindowSession path from Task 5 and task visuals from Task 6.
- Produces: D3D11-shareable task buffers with explicit synchronization, imported into DirectComposition; no Bitmap pixel extraction, CPU mapping, or rendered-pixel IPC copy in GPU mode.

- [x] Add a testable GPU frame counter/readback instrumentation and a gate asserting zero CPU readbacks in GPU mode for Breezy's current single-window host path. `art_hwui_resize` exercises the real HWND resize and checks `readbacks=0` at the new dimensions.
- [ ] Verify ANGLE/device initialization failure selects the configured software fallback and device removal retires/recreates task surfaces safely.
- [ ] Implement buffer sharing, fences, and DirectComposition updates; keep ownership and handle cleanup correct across app exit and broker restart.
- [ ] Complete ANGLE task-surface sharing/fence/device-loss fallback, then run ANGLE tests, full CTest, and Breezy regression gates in both GPU and software configurations. Current verification is partial: focused software interaction, ANGLE EGL/window, HWUI first-frame, and HWUI resize gates pass; Android BufferQueue/BLAST and the desktop task host are still prerequisites for the planned cross-process task-surface path.

### Task 9: Update capability documentation and release gates

**Files:**
- Modify: `README.md`
- Modify: `winand/SUPPORT.md`
- Modify: `docs/ROADMAP.md`
- Modify: `docs/design/2-nt-namespace-binder.md`
- Modify: `docs/design/3-interactive-rendering-and-gpu-presentation.md`
- Modify: `docs/design/4-android16-desktop-windowing.md`

- [ ] Mark only features exercised by tests as implemented; identify partial and unsupported Android contracts explicitly.
- [ ] Run `cmake --build --preset build-ninja-clang-debug` and `ctest --test-dir build/winand -C Debug --output-on-failure`.
- [ ] Run Breezy first-frame, search interaction, post-input doFrame, changed-frame, two-task, resize/focus, process-death, multi-display, software, and GPU integration gates.
- [ ] Run `git diff --check` and inspect the full diff and status; do not include generated output or machine-specific paths.
