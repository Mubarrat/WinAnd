# Interactive Android input and GPU presentation

## Status

**Approved design; not implemented.** This document describes the two phase
gates supplied for interactive rendering and hardware presentation. Approval
does not mean either gate has passed. The mission refers to four phases,
but detailed requirements for Phases 3 and 4 have not been supplied; this
design covers Phases 1 and 2 only.

The current Breezy Weather baseline is a resumed launcher Activity rendered
through a software Bitmap into the Win32 window. The goal is to retain that
software path as a fallback while making the normal path interactive and able
to present Android HWUI frames through ANGLE on D3D11 without copying pixels to
CPU memory.

## Current implementation

- `winand_framework.dll` owns a Win32 window, a D3D11 composition swap chain,
  a DirectComposition visual, and a runtime worker thread. Win32 mouse,
  wheel, keyboard, character, and IME messages are queued to that worker.
- `winand_art_bridge.dll` creates Android `MotionEvent` and `KeyEvent` objects
  and sends them through `ViewRootImpl.dispatchInputEvent`. Text is committed
  through the focused View's `InputConnection` when available. The dispatch
  path does not create an Android `InputChannel`.
- The runtime dispatches main-Looper work, uses `ViewRootImpl` state, draws the
  DecorView to a software Bitmap, copies its pixels to a host buffer, and
  returns that buffer to the Win32 thread for `UpdateSubresource` and
  `Present(1)`. The host currently requests frames on a 16 ms timer.
- The Binder broker supplies a synthetic `DISPLAY_EVENT_VSYNC` stream. Its
  SurfaceComposer event channel sends ticks every 16 ms, and
  `requestNextVsync` is accepted. WindowSession currently returns no input
  channel. The Android WindowManager/Surface and gralloc path is incomplete.
- Android 17 x86-64 EGL, GLES, `libhwui`, `libgui`, and `libnativewindow` ELF
  files are staged. A Windows ANGLE EGL/GLES runtime is not currently wired
  into CMake or staged beside WinAnd's Windows DLLs.

## Goals

1. Route host input through Android's `ViewRootImpl` input stages so Breezy
   Weather's Compose controls and text fields respond to mouse, wheel,
   keyboard, and IME input.
2. Let Android's invalidation and Choreographer scheduling drive redraws from
   the existing display vsync source. Deliver each completed frame to the
   Win32 host without waiting for `Present` on the Android runtime thread.
3. For `graphics.renderer = "gpu"`, give Android HWUI an ANGLE EGL/D3D11
   surface whose completed D3D resource can be presented through WinAnd's
   DirectComposition tree without CPU pixel readback. Retain the existing
   software renderer for explicit software mode and GPU initialization failure.
4. Keep the current Breezy Weather first-frame behavior and the full CTest
   suite passing at each phase boundary.

## Non-goals

- Implementing all Android WindowManager, SurfaceFlinger, Binder, or input
  dispatcher services.
- Extending support beyond the currently staged Android x86-64 ABI.
- Enabling ART JIT, changing APK contents, or changing package formats.
- Defining Phases 3 or 4 without their requirements.

## Approaches

### Selected: ANGLE EGL on D3D11

Use a Windows ANGLE build configured for its D3D11 renderer and connect the
Android EGL/HWUI surface contract to ANGLE-backed D3D resources. Keep the
existing D3D11 device and DirectComposition host as the presentation owner.
When the producer completes a buffer, hand the resource and its synchronization
state to the host window thread and present it there. The implementation must
preserve Android EGL/GLES ABI calls made by the staged AOSP graphics libraries;
the precise bridge between those guest ELF calls and Windows ANGLE is a
builder-level design item to validate before committing to the backend.

This route was selected by the user. It aligns with the named ANGLE/EGL to
D3D11 path and reuses the host's existing D3D11 device and composition tree.
It requires adding and staging the Windows ANGLE runtime and implementing the
Android-facing window/buffer bridge; the presence of Android `*_angle.so` ELF
files alone does not provide Windows D3D interop.

### Alternative: direct shared GraphicBuffer textures

Implement Android gralloc/`GraphicBuffer` allocation and synchronization over
shared `ID3D11Texture2D` resources, then connect those resources to the host
composition visual. This can avoid an EGL forwarding layer, but still needs a
working Android producer/consumer path and explicit cross-API ownership and
fence semantics. It was not selected because ANGLE was preferred for this
phase.

### Alternative: continue software presentation

Improve invalidation tracking and software frame scheduling while retaining
Bitmap readback. This is useful as the fallback and as the Phase 1 stepping
stone, but it does not meet the Phase 2 hardware-rendering gate and is not the
target architecture.

## Phase 1 design

### Input

- Keep Win32 message handling on the host window thread and queue bounded input
  records to the Android worker. Coalesce only consecutive pointer-move
  records; preserve button, key, wheel, and text ordering.
- Continue using Android event objects with correct source, action, button
  state, timestamps, repeat count, modifier state, client coordinates, and
  wheel axes. Deliver them on the Android thread through
  `ViewRootImpl.dispatchInputEvent`, which enters ViewRootImpl's input-stage
  queue. Deliver printable characters and IME result text through the focused
  View's `InputConnection.commitText`.
- Keep host window procedures non-blocking. Do not run Java callbacks or wait
  for frame presentation in the Win32 message handler.
- The automated interaction gate must exercise the real Win32 host and
  Android dispatch path. It should click Breezy Weather's “Add a new
  location” control, confirm input dispatch, and confirm a newly presented
  frame whose captured content differs from the launcher frame.

### Vsync and redraw

- Keep the synthetic SurfaceComposer display-event channel as the source of
  `DISPLAY_EVENT_VSYNC`; confirm event timestamps, sequence numbers, and
  Choreographer delivery on the Android main Looper.
- Let Android invalidation callbacks schedule `Choreographer.doFrame()` and
  `ViewRootImpl` traversal. Do not use a periodic host timer to redraw an
  unchanged hierarchy.
- Replace timer-driven polling with a completed-buffer/frame-ready signal.
  The Android worker should queue the completed frame to the host and resume
  only after the host has safely retained or consumed the resource. A blocked
  D3D `Present(1)` must not block Android input, Looper, or Choreographer
  work.
- Keep resize, minimize, focus, detach, and teardown paths synchronized with
  pending frame ownership. Drop stale-size buffers and release every buffer
  on success and failure.

## Phase 2 design

- Add a Windows ANGLE D3D11 dependency and stage the required DLLs beside the
  runtime using the existing runtime dependency staging rules. Pin the ANGLE
  version and document its license and architecture.
- Implement the Android-facing native-window and EGL integration required by
  the selected backend. This must connect real HWUI buffer production to a
  D3D11 resource; merely loading ANGLE or rendering an unrelated test triangle
  does not satisfy the gate.
- Present the completed D3D resource through the existing
  DirectComposition visual tree. Use GPU synchronization and resource sharing
  or GPU-side copies only; do not map the rendered surface into CPU memory or
  call `Bitmap.getPixels` in GPU mode.
- Keep renderer selection compatible with `graphics.renderer`. Explicit
  software mode must use the existing Bitmap path. GPU mode may fall back to
  software only when ANGLE/device/surface initialization is unavailable, and
  diagnostics must identify the selected backend and fallback reason.
- Add frame lifetime and synchronization tests for resize, rapid invalidation,
  minimized windows, device loss, and shutdown while a frame is pending.

## Verification gates

### Phase 1

- Build with the documented `build-ninja-clang-debug` preset and run the full
  `ctest --test-dir build/winand --output-on-failure` suite.
- Add focused tests for input ordering/coalescing, pointer capture cancellation,
  wheel axes, key repeat/up state, UTF-16/IME commit, frame-request wakeups,
  and frame ownership across resize and shutdown.
- Add a Windows DevTools/UI integration test that launches the Breezy Weather
  package, captures the first visible frame, injects the click through the
  actual Win32 host window, and verifies a changed presented frame after
  Android input dispatch. A first-frame event alone is insufficient.
- Re-run the existing Breezy Weather first-frame check and compare its window
  size, launcher Activity, and rendered baseline with the recorded pre-change
  result.

### Phase 2

- Run the complete CTest suite and the Phase 1 Breezy Weather interaction
  check with both GPU mode and explicit software fallback.
- Require runtime diagnostics to identify ANGLE's D3D11 backend and the
  presented Android surface. Require counters or instrumentation proving
  zero CPU maps/readbacks and zero Bitmap pixel extraction in GPU mode.
- Use a test-only D3D capture to compare the first and post-click frames. Keep
  capture readback outside the production renderer path and report it as test
  instrumentation, not as a property of normal presentation.
- Verify initialization fallback on unavailable ANGLE/device/surface, while
  ensuring rendering failures after successful GPU initialization are
  reported rather than silently hiding a broken GPU path.

## Documentation updates with implementation

Update the README project-status snapshot, `winand/SUPPORT.md`,
`docs/ROADMAP.md`, and this design page as capabilities change. Keep
implemented, partial, planned, and unsupported behavior distinct. Update the
design index when this proposal is accepted.

## Risks and open engineering checks

- The Windows ANGLE entry points and AOSP Android EGL/GLES ABI are different
  interfaces. A small Windows build/runtime spike must prove the guest-to-host
  EGL boundary before the full renderer is implemented.
- Android's current WindowSession reply returns no `InputChannel`, and
  `ViewRootImpl` attachment is partial. Confirm whether direct
  `dispatchInputEvent` is sufficient for the Compose interaction gate or if a
  paired InputChannel and receiver must be added.
- A shared D3D resource must be synchronized across the ANGLE and WinAnd host
  threads without retaining a borrowed resource past its producer lifetime.
- The current repository has pre-existing working-tree edits in unrelated
  files. Implementation must preserve them and keep its patch limited to the
  rendering/input work.
- The mission introduction mentions four phases, but this proposal includes
  only the Phase 1 and Phase 2 requirements currently available.
