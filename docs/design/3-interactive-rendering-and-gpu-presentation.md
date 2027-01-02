# Interactive Android input and GPU presentation

## Status

Percentages are engineering-completeness estimates for the stated scope, not
test-pass rates.

**Phase 1 implementation estimate: 60%.** The focused `art_first_frame` gate
passes. `art_interaction` dispatches “Add a new location,” launches
`SearchActivity`, observes a changed software-frame fingerprint, and records a
newer Choreographer `doFrame`. The detached software fallback dispatches to
DecorView when ViewRootImpl has no input pipeline; it does not create or
exercise a native Android `InputChannel`. The interaction test checks dispatch of all three mouse hover actions.
Idle mouse motion now maps to `ACTION_HOVER_ENTER`, `ACTION_HOVER_MOVE`, and
`ACTION_HOVER_EXIT` and uses the existing generic-motion dispatch path. The host also forwards up to 16 touch contacts, preserving IDs and
encoding the changed index for pointer down and up. Touch pressure is synthetic.
Mapped `WM_KEYDOWN`/`WM_KEYUP` messages become Android `KeyEvent`s, and
`WM_CHAR` commits text through `InputConnection`. `VK_BROWSER_BACK` maps to
Android `KEYCODE_BACK`. Wheel, IME composition, and general window lifecycle
coverage remain incomplete.

The native host creates its HWND and DirectComposition resources hidden while
ART starts. It no longer paints the packaged app icon or fades the first
Activity frame over an icon splash. The HWND is shown after its first software
frame has been presented; the app icon remains in the normal title-bar and
taskbar slots.

The host does not reveal a blank swap chain when the runtime signals ready.
It stays hidden until the first Android frame has been successfully presented
and its DirectComposition commit succeeds. Then the host shows and updates the
HWND and asks Windows to foreground it. Presentation applies no host-invented
scale, fade, or expand animation.

Frame pacing is source-driven and asynchronous. Tick sources are: one
pacer thread per attached monitor ticking at that monitor's own refresh
period, plus immediate wakes from input devices and resizes. All sources
feed a single deduplicated pending-frame request, so simultaneous ticks
collapse to one frame. Pacers run off the UI thread, do not run while
minimized, and request startup frames while the HWND is hidden. Guest
relayout and drawing happen on the runtime worker, so Win32 never waits
on Android frame work. Resizes
publish the new chain before presenting the first correctly-sized frame
(no one-frame-stale live resize). In AOSP, the activity-open animation is a
WindowManager/SurfaceFlinger feature: `SurfaceAnimationRunner` (system
server) evaluates the window animation per vsync and applies
matrix/alpha/crop to the activity's animation leash via
`SurfaceControl.Transaction` (`WindowAnimationSpec.apply`). WinAnd runs no
guest system server and its broker SurfaceComposer service does not yet
apply leash transactions, so no Android-computed transform exists to apply.
Driving the host visual from Android leash transactions is the scoped
follow-up if system animations are required; it belongs to the
SurfaceControl transaction channel below, not to host-side animation
inventions.

Android 17 source confirms the missing boundary: attached
`ViewRootImpl.updateBlastSurfaceIfNeeded()` creates or updates a
`BLASTBufferQueue` against its `SurfaceControl` during traversal. WinAnd's
minimal `WindowSession` does not return a compositor-backed `SurfaceControl`
or producer. The detached fallback now advances Choreographer in the tested
Breezy click flow, but this does not verify normal attached ViewRootImpl input
or Surface/BLAST rendering.
Phase 2 has an opt-in pinned ANGLE/D3D11 package, an ART symbol resolver hook,
and guest-ABI probes:
`AngleEglBridge` maps EGL display/config/context/pbuffer, D3D texture client
buffer, device query, EGL current-context/config/surface/lifecycle calls,
optional image/sync/damage entry points, and basic GLES clear/flush calls from
real x86-64 ELF fixtures. Optional `eglGetProcAddress` pointers follow the
extensions advertised by the active ANGLE display; the pinned D3D11 package
does not advertise `EGL_KHR_fence_sync`. One probe creates the EGL device from a host D3D11 device, renders
into a host-created BGRA texture, then verifies the host can enqueue a GPU copy
and poll completion; test-only staging readback confirms the expected color.
The fixture also renders on a worker while the host queues D3D copies on the
same immediate context with `ID3D11Multithread` protection enabled; it passed
ten consecutive focused runs. The host enables immediate-context protection when available.
The guest EGL fixture draws directly into buffer zero of a composition swap
chain for three presents, then verifies that resize succeeds. The `guest_angle_window` test runs the guest ELF through the actual
Win32 host and checks three presents. The `direct_composition` test exercises
the same frame contract with D3D11 alone. A `CompositionBackBuffer` frame has no pixel pointer, stride
or byte count. The host skips upload and acknowledges after Present. Surface
detach and resize are serialized on the runtime worker. Both Breezy interaction
tests resize the window twice after opening location search. The GPU test
requires a newer swap for the search Activity and DirectComposition presentation
at each client size. ANGLE signals the waiting frame worker after flushing
the host buffer. The worker checks the swap sequence before and after waiting
so a frame that finished early is accepted only once.

While WinAnd draws manually, the Looper pump calls
`ViewRootImpl.unscheduleTraversals()` before dispatch. This keeps the callback
and queue barrier in sync when the Activity changes. Removing the barrier
directly leaves a stale token and can break SearchActivity creation.

The host keeps at most one delayed asynchronous Handler wake pending (16 ms)
so an idle queue can return to rendering. During resize, DirectComposition
presents completed intermediate frames at native scale while Android lays out
the latest client dimensions. The worker resizes a spare swap chain while the
visible chain remains attached. After Present, the host commits the replacement
and its orientation together. WM_SIZING starts layout without changing the
proposed rectangle. WM_SIZE and WM_EXITSIZEMOVE supply the actual client
bounds. A completed frame never repositions the HWND. The client can still
outgrow the latest frame when rendering falls behind. Only an exact size
match completes the resize. The Activity renderer still returns
`Bgra8` frames in software mode. GPU mode uses a separate direct HWUI frame
contract.

GPU mode is the default when the build includes ANGLE (no environment
opt-in required; `graphics.renderer: "software"` forces the software path).
The DevTools
`art_hwui_resize` gate initializes HWUI on ANGLE/D3D11 and presents Breezy
directly into the host composition swap-chain buffer; it verifies the first
frame reports `readbacks=0`. The same gate resizes the actual window, releases
the EGL client-buffer surface before DXGI `ResizeBuffers`, and verifies a new
frame at the updated dimensions. HWUI uses the host-isolated display/vsync
configuration and a host-backed EGL client-buffer surface. This is not yet Android's normal
`ANativeWindow`/gralloc/BufferQueue/BLAST producer path, and normal attached
ViewRootImpl rendering is still unavailable.

A profiled direct-GPU Breezy launch on December 12, 2026 reached its first
direct HWUI frame 5.860 seconds after the DAP launch request. The run measured
ART ELF loading at 281 ms, framework ELF loading at 875 ms, VM creation at
1.015 seconds, main-thread initialization at 937 ms, parallel typeface setup
at 1.062 seconds, Activity creation at 547 ms, and launcher setup at 1.141
seconds. These phase timings overlap and should not be added together. The
first-frame latency remains above the 1–3 second goal. Reproduce the GPU path
with `ctest --test-dir build/winand-jit-local -C Release -R
winand_devtools.art_hwui_resize -V`; set `WINAND_PROFILE_STARTUP=1` to print
the phase timings with the direct-frame and resize checks.

Set `WINAND_HWUI_EGL_DIAGNOSTICS=1` to log ANGLE context
creation, `eglMakeCurrent`, its EGL error, and the current GL version/vendor.
This identifies whether Skia context creation begins with an invalid EGL
context or with GL interface validation. It is diagnostic only.

The mission refers to four phases,
but detailed requirements for Phases 3 and 4 have not been supplied; this
design covers Phases 1 and 2 only.

The current Breezy Weather baseline is a resumed launcher Activity. Software
mode renders through a Bitmap; GPU mode renders Android HWUI through ANGLE on
D3D11 directly into the Win32 composition swap chain without copying pixels to
CPU memory. The software path remains available as a fallback.

**First-frame-only reveal verification (2026-12-31):** The complete
Windows CTest run passed 78/91. The new software and DirectComposition
visibility gates passed; they assert the host HWND is hidden before frame
presentation, then visible with non-zero client bounds after the first
committed frame. The packaged Breezy Weather first-frame test still timed
out at 180 seconds, and all seven configured ART DevTools gates failed or
timed out. No claim is made that a packaged Android frame was rendered.

## Current implementation

**First-frame window reveal (2026-12-31):** The Win32 host stays hidden
during startup and is shown only after the first successful frame presentation
and DirectComposition commit. Focused CTest passed 6/6, including regressions
that verify hidden-before-frame and visible-with-nonzero-client-bounds after
software and DirectComposition frame commits. A packaged Breezy Weather launch
verified its HWND remains hidden before a frame; its Android first-frame gate
still timed out. The HWND and composition target are created before Activity
startup. Windowless service activation and Binder-controlled HWND creation
are not implemented.

- `winand_framework.dll` owns a Win32 window, a D3D11 composition swap chain,
  a DirectComposition visual, and a runtime worker thread. Win32 mouse,
  wheel, keyboard, character, and IME messages are queued to that worker.
  `WM_MOUSELEAVE` is tracked and forwarded as an explicit pointer-leave input.
- The native host uses the upstream cw32 `WndImpl`/`MsgTraits` dispatch,
  window/message-loop, input-state, shell/icon, version, multimedia, and COM
  facades. The duplicate framework window/menu/message-trait wrappers have
  been removed. D3D11/DXGI/DirectComposition and the currently unwrapped
  monitor, mouse-leave, pointer-info, and IME APIs remain direct SDK boundaries.
- `winand_art_bridge.dll` converts Win32 pointer, wheel, keyboard, character,
  and IME input to Android `MotionEvent` and `KeyEvent` objects. When a
  `WindowInputEventReceiver` exists it queues through `ViewRootImpl`; in the
  detached software fallback, which has no ViewRoot input pipeline, the
  runtime dispatches the Android event directly to DecorView. This path is
  verified for the Breezy search click but is not native
  `InputChannel`/ViewRoot input-stage delivery.
  Idle pointer movement emits Android hover enter/move/exit events as generic
  mouse motion; active primary-button movement remains a touch gesture.
  Printable text is committed through the focused View's `InputConnection`
  when available. The DevTools click gate passes through this fallback.
- Same-process Activity transitions reuse the attached Window because a
  second root cannot attach through the incomplete WindowSession. The runtime
  pumps the main Looper against the synthetic display-vsync source, redraws
  after input, draws the DecorView to a software Bitmap, and copies its pixels
  to a host buffer. The runtime worker releases that buffer after the window
  thread uploads it with `UpdateSubresource`, before `Present(1)`.
- The host V2 runtime path does not use the 16 ms timer. Android input
  invalidation requests an immediate frame; subsequent frame requests return
  to the Looper/vsync wait. The software renderer still extracts Bitmap pixels
  into CPU memory.
- The Binder broker supplies synthetic `DISPLAY_EVENT_VSYNC` events on
  `requestNextVsync`, one event per request. The channel does not send
  unsolicited ticks. `ISurfaceComposer.createConnection()` now
  returns a per-caller broker-owned `ISurfaceComposerClient` endpoint. Its
  `createSurface()` handles a null-parent request with validated
  `LayerMetadata` and returns a broker-owned `android.Layer.LayerHandle` plus
  layer ID. `WindowSession` still does not serialize a `SurfaceControl` in its
  relayout result, and the layer is not attached to a compositor or buffer
  producer; the Android `SurfaceControl`/BLAST rendering path remains
  unavailable. WindowSession currently returns no input channel. `libbionic-win` has tested guest `AF_UNIX` `SOCK_SEQPACKET`
  socketpair support for Android's intended transport, but no input-channel
  endpoint is created or consumed by the runtime. The Android
  WindowManager/Surface and gralloc path is incomplete.
- Android 17 x86-64 EGL, GLES, `libhwui`, `libgui`, and `libnativewindow` ELF
  files are staged. The optional `WINAND_ANGLE_PACKAGE_ROOT` CMake path stages
  the pinned ANGLE runtime DLLs and license notice beside the ART bridge. GPU
  is the default renderer in such builds; the bridge initializes ANGLE and
  renders HWUI into an EGL client-buffer surface over DirectComposition
  swap-chain buffer zero. The DevTools first-frame and resize gates verify the
  updated dimensions and `readbacks=0`. This is a single-window host-backed
  surface; the normal Android `ANativeWindow`/gralloc/BufferQueue/BLAST path,
  attached ViewRootImpl lifecycle, and complete EGL/GLES ABI remain incomplete.

## Goals

1. Route host input through Android's `ViewRootImpl` input stages so Breezy
   Weather's Compose controls and text fields respond to mouse, wheel,
   keyboard, and IME input.
2. Let Android's invalidation and Choreographer scheduling drive redraws from
   the existing display vsync source. Deliver each completed frame to the
   Win32 host without waiting for `Present` on the Android runtime thread.
3. Keep the current single-window ANGLE EGL/D3D11 host-backed HWUI path working
   through resize and lifecycle transitions without CPU pixel readback. Then
   implement Android's `ANativeWindow`/BufferQueue/BLAST surface contract so
   Android-owned completed buffers can be presented through WinAnd's
   DirectComposition tree. Retain software rendering as the fallback.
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
The repository pins ANGLE chromium_7258#3 and can stage the Windows runtime
when `WINAND_ANGLE_PACKAGE_ROOT` points at that x64 package. Typed guest
wrappers are connected to the ART relocation resolver, but the production
bridge is not initialized and the Android-facing window/buffer bridge is not
implemented. Android `*_angle.so` ELF files alone do not provide Windows D3D
interop.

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

## Phase 1 result and remaining limits

### Input

- Keep Win32 message handling on the host window thread and queue bounded input
  records to the Android worker. Coalesce only consecutive pointer-move
  records; preserve button, key, wheel, and text ordering.
- Android event objects carry the source, action, button
  state, timestamps, repeat count, modifier state, client coordinates, and
  wheel axes. They enter ViewRootImpl's input-stage queue through
  `enqueueInputEvent` with no `InputEventReceiver`. Printable characters and
  IME result text use the focused View's `InputConnection.commitText` when it
  is available.
- Keep host window procedures non-blocking. Do not run Java callbacks or wait
  for frame presentation in the Win32 message handler.
- **Previously verified:** the focused real-window gate posted mouse
  messages to the real Win32 HWND, observes the ViewRootImpl raw-input route,
  and the `SearchActivity` launch with a changed software-frame fingerprint.
  That behavior is not passing in the latest checkout. The
  `IActivityTaskManager.startActivity` parser follows the serialized Intent
  field order used by the verified request.
- **20% implemented:** the broker returns no native Android `InputChannel`, and the
  detached software fallback dispatches directly to DecorView. This is not
  native InputChannel transport or ViewRootImpl input-stage delivery. Wheel, keyboard,
  character, IME composition, arbitrary Activity stacks, and normal window
  lifecycle are not covered by the search click gate.

### Vsync and redraw

- **Implemented and tested for the software fallback:** the SurfaceComposer
  event channel returns one `DISPLAY_EVENT_VSYNC` per AIDL
  `requestNextVsync`. Input invalidation requests a frame; the V2 host waits on
  Android main-Looper work between frame requests and does not use the legacy
  16 ms host timer. The Breezy interaction gate records a newer Choreographer
  `doFrame` after the search click. The host wakes both workers sharing its
  condition variable so frame requests and acknowledgements cannot be consumed
  by the wrong predicate waiter.
- **Still incomplete:** the detached root has no attached Surface/BLAST queue,
  so this test does not verify normal attached ViewRootImpl input or Android
  window rendering. The software renderer is not a GPU surface renderer.
- The Android worker queues each completed frame to the host and resumes after
  the host consumes the software buffer, before the host's vsynced `Present(1)`
  call. A blocked
  D3D `Present(1)` must not block Android input, Looper, or Choreographer
  work.
- Keep resize, minimize, focus, detach, and teardown paths synchronized with
  pending frame ownership. Drop stale-size buffers and release every buffer
  on success and failure.

## Phase 2 design

- **60% implemented:** pin and stage the Windows ANGLE D3D11 runtime when
  explicitly configured. The bridge initializes ANGLE for HWUI and presents
  into a host swap-chain client buffer; first-frame and resize gates report
  zero pixel readbacks. The Android native-window and producer lifecycle is
  still absent, so this does not provide a general Android EGL window surface.
- **20% implemented:** `ISurfaceComposer.createConnection()` returns a
  client Binder; `ISurfaceComposerClient.createSurface()` accepts a null-parent
  request and returns a layer Binder identity and ID. The broker does not yet
  create a compositor layer or a GraphicBufferProducer. Android 17
  `ViewRootImpl` obtains its rendering `Surface` through a valid
  `SurfaceControl` and `BLASTBufferQueue`, but WinAnd's `WindowSession` still
  returns layout/configuration values without a window `SurfaceControl`.
- Replace the host-backed EGL surface with Android-facing native-window and
  BufferQueue/BLAST integration. Connect Android-owned HWUI buffer production
  and its synchronization to D3D11 resources; the present client-buffer path
  is an intermediate single-window integration, not that Android surface
  contract.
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

- [x] The Breezy DevTools click/hover gate launches `SearchActivity`, checks a
  changed software-frame fingerprint, and observes a newer Choreographer
  `doFrame`. The 8-test focused rendering/input/ANGLE set passes.
- [ ] Pass full CTest. The latest full run passed 71/76 tests. Software
  interaction and ANGLE resize pass; ANGLE interaction fails before confirming
  dispatch and the updated frame. JIT reaches compiled app methods and its
  execution marker but faults in `libart.so` during Activity construction
  before the first frame. The AOT test renders a frame and then sees an ART
  access violation. `binder_services` fails the Android 17 WindowSession
  out-parameter assertion; Binder source was not changed for this work.
- [ ] Add remaining focused tests for input ordering/coalescing, pointer
  capture cancellation, wheel axes, key repeat/up state, UTF-16/IME commit,
  frame-request wakeups, and frame ownership across resize and shutdown.
- [ ] Complete normal attached ViewRootImpl dispatch through Android's
  `InputChannel`; the current passing Breezy interaction test uses the detached
  DecorView fallback.
- [x] Pass the Windows DevTools/UI integration test that launches Breezy Weather,
  posts click messages to the actual Win32 host HWND, observes Android input
  dispatch and SearchActivity launch, verifies advancing Choreographer
  `doFrame` timestamps, and confirms a changed software-frame fingerprint for
  the new Activity. The test does not depend on desktop occlusion or window
  activation.
- [ ] Re-run the existing Breezy Weather first-frame check and compare its window
  size, launcher Activity, and rendered baseline with the recorded pre-change
  result.

### Phase 2

- [ ] Run the complete CTest suite and the Phase 1 Breezy Weather interaction
  check with both GPU mode and explicit software fallback. Both interaction
  gates pass independently of compiled ART execution.
- [x] Runtime frame events identify direct HWUI host presentation and report
  `readbacks=0`; the ANGLE/D3D11 Breezy first-frame and resize gates pass.
- [x] Use a test-only D3D capture to verify the rendered buffer. Keep
  capture readback outside the production renderer path and report it as test
  instrumentation, not as a property of normal presentation.
- [ ] Verify initialization fallback on unavailable ANGLE/device/surface, while
  ensuring rendering failures after successful GPU initialization are
  reported rather than silently hiding a broken GPU path.

## Documentation updates with implementation

Update the README project-status snapshot, `winand/SUPPORT.md`,
`docs/ROADMAP.md`, and this design page as capabilities change. Keep
current completion percentages, planned work, and unsupported behavior
distinct. Percentages are engineering estimates, not test-pass rates. Update
the design index when this proposal is accepted.

## Risks and open engineering checks

- The Windows ANGLE entry points and AOSP Android EGL/GLES ABI are different
  interfaces. A small Windows build/runtime spike must prove the guest-to-host
  EGL boundary before the full renderer is implemented.
- Android's current WindowSession reply returns no `InputChannel`. The
  detached software fallback's direct DecorView route passes the Compose click
  gate, but it is not ViewRoot input-stage delivery. Keyboard focus, IME
  composition, additional windows, and general Activity lifecycle still need
  tests before treating it as a complete input/window path.
- A shared D3D resource must be synchronized across the ANGLE and WinAnd host
  threads without retaining a borrowed resource past its producer lifetime.
- The current repository has pre-existing working-tree edits in unrelated
  files. Implementation must preserve them and keep its patch limited to the
  rendering/input work.
- The mission introduction mentions four phases, but this proposal includes
  only the Phase 1 and Phase 2 requirements currently available.
