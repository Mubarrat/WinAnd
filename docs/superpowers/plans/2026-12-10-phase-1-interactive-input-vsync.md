# Phase 1: Interactive Input and Vsync Rendering Implementation Plan
> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Route host input into Breezy Weather's Android ViewRoot input pipeline and make invalidation/vsync-driven frames appear in the Win32 host without waiting for `Present` on the Android worker.

**Architecture:** Preserve the existing Win32 window thread, bounded runtime work queue, Android runtime worker, synthetic SurfaceComposer `DISPLAY_EVENT_VSYNC` source, and software renderer. Replace the periodic redraw timer with a frame scheduling/wakeup model driven by Android main-Looper/Choreographer work. Continue presenting borrowed software frames on the host thread after the worker can safely resume. Keep event ordering and cancellation explicit. Extend the DevTools adapter test path to inject input into the real host and compare captured frames.

**Tech Stack:** C++20 (framework target uses C++23), Windows x64, clang-cl, CMake/Ninja, Android 17 x86-64 ART, Win32 messages, Java Native Interface, CTest, DevTools DAP adapter.

**Spec:** [Interactive Android input and GPU presentation](../../design/3-interactive-rendering-and-gpu-presentation.md)

## Global Constraints

- Preserve the existing user working-tree edits; scope implementation to Phase 1 files and affected docs.
- Keep package/build preparation separate from direct app launch. Do not change package formats or supported ABI.
- Keep `graphics.renderer=software` and the current Breezy Weather launcher baseline working at the Phase 1 boundary.
- Do not claim InputChannel integration unless it is implemented and exercised. First test the existing `ViewRootImpl.dispatchInputEvent` route against Breezy's control; if it fails, implement the smallest WindowSession/InputChannel receiver path needed and test it.
- Keep Win32 window procedures non-blocking. No Android callback or `Present(1)` wait on the window thread's input handling path.
- Do not add tests to the current checkout until implementation begins. During implementation, add tests before production changes.

## Review Focus

1. Input queue order and consecutive pointer-move coalescing, including full queue and shutdown behavior.
2. Pointer down/move/up/cancel state, capture loss, resize, and client coordinate conversion.
3. Mouse wheel axis/sign, keyboard down/up/repeat/modifiers, UTF-16/IME commit ordering.
4. Vsync sequence/timestamp delivery, invalidation-driven frame requests, no timer redraw of unchanged content.
5. Frame lifetime and resize/minimize/shutdown races while `Present(1)` is pending.
6. Real Breezy Weather button click, post-input dispatch evidence, changed presented frame, and unchanged first-frame baseline.

---

## Task 1: Add deterministic frame scheduling and input-queue regression coverage

**Files:**
- Modify `winandsys/winand_framework/src/native_host.cpp`
- Modify `winandsys/winand_framework/tests/framework_tests.cpp`
- Modify `winandsys/winand_runtime/src/art_input_dispatcher.cpp` only if an integration seam is required for observable dispatch completion
- Modify `winandsys/winand_runtime/tests/art_input_mapping_tests.cpp`
- Modify the relevant CMake source list only if a new scheduler/queue source file is introduced

- [ ] **Step 1: Write failing tests** for frame request coalescing/wakeup, queue ordering, pointer capture cancellation, wheel vertical axis/sign, key repeat/up, and UTF-16/IME commit sequencing. Exercise production queue/mapping helpers; do not reimplement them in test code.
- [ ] **Step 2: Run focused tests and record the expected failures:** `cmake --build --preset build-ninja-clang-debug --target winand_framework_tests winand_runtime_input_mapping_tests` then `ctest --test-dir build/winand -R "winand_framework|winand_runtime.input_mapping" --output-on-failure`.
- [ ] **Step 3: Implement the smallest production changes** that make scheduling and event-state behavior explicit. Preserve existing ABI struct layout unless all callers and fixture compatibility are updated together.
- [ ] **Step 4: Rebuild and rerun focused tests** using the same commands; confirm the input queue remains bounded and non-coalescible events retain order.

## Task 2: Drive Android traversal from display vsync and invalidation

**Files:**
- Modify `winandsys/winand_runtime/src/art_vm_startup.cpp`
- Modify `winandsys/winand_runtime/src/art_vm_startup.h`
- Modify `winandsys/winand_runtime/src/art_bridge.cpp`
- Modify `winandsys/winand_runtime/src/art_software_renderer.cpp` and its header if frame dirtiness/completion needs a renderer-facing signal
- Modify `winandsys/winand_framework/src/native_host.cpp`
- Modify `winandsys/winand_runtime/tests/art_vm_session_tests.cpp`
- Modify or add focused runtime scheduling tests and register them in `winandsys/winand_runtime/CMakeLists.txt`

- [ ] **Step 1: Add failing runtime tests** for repeated `DISPLAY_EVENT_VSYNC` sequence/timestamp consumption, frame wakeup after invalidation, and idle behavior when the hierarchy is unchanged. Include Looper quit/error propagation.
- [ ] **Step 2: Run the focused runtime test:** `cmake --build --preset build-ninja-clang-debug --target winand_art_vm_session_tests` and `ctest --test-dir build/winand -R "winand_runtime.art_vm_session" --output-on-failure`.
- [ ] **Step 3: Implement continuous Choreographer scheduling** so accepted vsync ticks run Android frame callbacks and traversal; replace unconditional host timer polling with a completed-frame/request signal. Maintain a bounded/coalescing policy for redundant frame requests without dropping input or lifecycle records.
- [ ] **Step 4: Keep host presentation asynchronous to Android work.** The worker may wait for the host to retain/copy a software frame buffer, but must be released before host `Present(1)`; stale-size frames must be acknowledged and discarded.
- [ ] **Step 5: Run focused tests** and inspect structured runtime events for repeated vsync, doFrame/traversal, frame-ready, and present sequencing.

## Task 3: Add real-window Breezy Weather interaction gate

**Files:**
- Modify `devtools/tests/dap_session_tests.cpp`
- Modify `devtools/CMakeLists.txt`
- Modify `winandsys/winand_framework/src/native_host.cpp` only if the test exposes a host integration gap
- Modify `winandsys/winand_runtime/src/art_input_dispatcher.cpp` only if the test exposes Android dispatch failure
- Modify relevant docs: `README.md`, `winand/SUPPORT.md`, `docs/ROADMAP.md`, `docs/design/3-interactive-rendering-and-gpu-presentation.md`, `docs/design/README.md` as warranted by implemented status

- [ ] **Step 1: Write a failing Windows integration test** that starts the packaged Breezy Weather EXE through DevTools, records the initial `app.frame.rendered` capture, injects click down/up through the real host HWND at the “Add a new location” control, waits for Android input dispatch, and verifies a subsequent presented capture differs. Use isolated `WINAND_DATA`; do not change user app data.
- [ ] **Step 2: Run the focused DevTools integration test** with `WINAND_ART_TEST_PROGRAM` set to the current Breezy executable and capture its failure evidence.
- [ ] **Step 3: Fix only the failing boundary**. If `dispatchInputEvent` does not reach the app, add and test the minimal InputChannel/session contract before considering the click gate satisfied.
- [ ] **Step 4: Re-run the focused gate**. Verify the screenshot/frame delta, button transition into location search, input-dispatch events, and returned-to-host presentation. A first-frame event alone is insufficient.
- [ ] **Step 5: Re-run Breezy first-frame and baseline checks** with clean isolated app data, compare the launcher Activity, dimensions, and first visible content to the recorded baseline.
- [ ] **Step 6: Update status documentation** so it distinguishes implemented Phase 1 behavior from remaining Phase 2 work.

## Task 4: Verify the Phase 1 boundary

**Files:** no planned source changes; make a fix task first if verification finds a defect.

- [ ] **Step 1: Build:** `cmake --build --preset build-ninja-clang-debug`.
- [ ] **Step 2: Run full suite:** `ctest --test-dir build/winand --output-on-failure`.
- [ ] **Step 3: Run the Breezy interaction and first-frame checks** under DevTools with isolated `WINAND_DATA`.
- [ ] **Step 4: Review the complete diff and docs**; confirm the prior working-tree edits remain untouched and the design page only marks capabilities actually demonstrated.

## Execution Notes

The currently staged Android libraries support x86-64. The existing renderer manually draws DecorView to a software Bitmap and reads pixels with `Bitmap.getPixels`; Phase 1 intentionally preserves that presentation backend. The synthetic display event stream and `PumpMainLooper()` exist, but their current code path has not yet demonstrated continuous Choreographer-driven traversal. The direct dispatch path does not create an InputChannel, so the Breezy interaction gate determines whether that partial attachment is adequate.
