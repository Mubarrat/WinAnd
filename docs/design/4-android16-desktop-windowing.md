# Android 16 desktop windowing for WinAnd

## Review status

Percentages are engineering-completeness estimates for the stated scope, not
test-pass rates.

**Overall implementation estimate: 40%.** The Breezy software frame-loop baseline and the
opt-in direct HWUI/D3D11 frame and resize gates pass. The broker owns a tested
in-memory task/window state model and a bounded,
cross-process Section/Event channel with mutex-protected queues. Binder
launch/window transactions do not yet use that model, and there is no desktop
host/taskbar integration. This design captures the requested Android 16 desktop
behavior without a virtual machine.
It uses separate Windows processes for Android apps and a shared
desktop/window-management authority. The selected IPC direction is documented
Windows file-mapping Sections and private-namespace Events. Raw ALPC and
busy-spinning queues are out of scope.

## Intent

WinAnd should run Android apps as tasks in a desktop session, not present one
Activity as the content of one Windows app window. Users should be able to run
multiple app tasks, move and resize their freeform windows, focus and switch
between them, minimize and restore them, and retain their window state. Android
framework behavior must remain the source of task, Activity, window, surface,
configuration, and input state. Windows provides the native process, display,
input, and graphics backends; it is not a substitute task manager.

Android 16's desktop-windowing reference includes multiple simultaneously
resizable app windows, a desktop taskbar, tiling, multiple desktops, and
persistent window state. The behavior is device/display-feature gated in AOSP;
WinAnd exposes its supported choices through configuration instead of depending
on an Android device overlay. The Android 16 behavior is the compatibility
target. The current staged framework is Android 17, so Binder and parcel
compatibility must be implemented against the exact staged framework revision
and tested at that boundary.

## Current WinAnd boundary

- Each packaged Android app runs in its own Windows process and ART instance.
- `winandsys.exe` is already a per-installation Binder broker. It owns a tested
  subset of service registration, process identity, Binder routing, and a
  versioned Section/Event transport.
- The broker-owned `DesktopState` stores stable task/display/client IDs,
  package and Activity-stack identity, bounds, fullscreen/freeform mode,
  focus/visibility, z-order, and generations. It validates input, rejects stale
  window updates, applies single-task/multiple-instance reuse policy, and
  removes tasks when a client exits. It currently accepts only display 0.
- Desktop requests and events travel over a per-client generation-bound Section
  channel. Fixed-size records are serialized by a named mutex, use bounded
  request/event queues and Events for work/backpressure, validate sequence and
  payload fields, and coalesce adjacent pointer moves. Tests cover concurrent
  cross-process senders, queue saturation, abandoned-mutex recovery, and client
  exit. No Android app creates tasks through this channel yet.
- `BuiltinActivityTaskManager` still recognizes only a narrow Activity launch
  request; Binder launch/window transactions do not yet create or update the
  `DesktopState` model.
- `BuiltinWindowSession` returns screen-sized configuration and layout records,
  but no `SurfaceControl`, buffer producer, or `InputChannel`.
- `winand_framework.dll` creates one native host window and DirectComposition
  swap chain. Software mode draws a DecorView Bitmap and uploads its pixels.
  With the staged ANGLE package (GPU is the default renderer;
  `graphics.renderer: "software"` opts out), HWUI renders to an EGL
  client-buffer surface wrapping swap-chain buffer zero; DevTools verifies a
  first frame and window resize with
  `readbacks=0`. This does not expose an Android task/surface tree to a desktop
  shell and does not implement `ANativeWindow`, gralloc, BufferQueue, or BLAST.
  The HWND remains hidden during ART startup, and the host shows it only
  after presenting the first Activity frame. The centered app-icon splash and
  first-frame fade have been removed. Idle Win32 pointer motion is mapped to
  Android hover enter/move/exit events; the Breezy DAP test checks all three
  dispatches. App-specific hover styling remains unverified.
- Breezy has first-frame and interaction gates. The click tests verify a changed
  software frame or a newer direct HWUI swap, plus Choreographer progress
  and two resizes after opening location search.
  Retain these gates at each implementation boundary; the normal attached
  input and surface path remains incomplete.

## Goals

1. Maintain Android-owned display, task, Activity-stack, window, focus, bounds,
   and visibility state across multiple app processes.
2. Support fullscreen and freeform tasks; move, resize, maximize, minimize,
   restore, focus, reorder, switch, and close them with Android-consistent
   lifecycle and configuration updates.
3. Provide an Android-style desktop shell with a taskbar and task/window
   controls. Keep shell presentation independent from task/window semantics.
4. Route mouse, wheel, keyboard, text, IME, and capture-cancel input through
   Android window/input dispatch. Do not use direct DecorView dispatch as the
   normal path.
5. Give each task an Android surface backed by a shared GPU resource in GPU
   mode, with a software shared-memory fallback. Present frames without CPU
   readback in GPU mode and without blocking the Android UI thread on host
   presentation.
6. Expose independent, validated configuration for desktop mode, shell,
   process placement, IPC transport, input path, surface transport, renderer,
   display scaling, and persistence.
7. Preserve the existing per-app process and ART model. Do not introduce an
   Android VM or claim that same-user process separation is an Android security
   sandbox.

## Non-goals

- Porting all of Android `system_server`, every system service, or the entire
  Android launcher stack to Windows.
- Replacing Windows with a virtual machine, emulator, or guest kernel.
- Implementing unsupported Android ABIs or arbitrary framework/service APIs.
- Using raw `NtAlpc*` APIs as a required transport.
- Allowing unbounded, busy-spinning shared-memory queues.

## Approaches

### A. One in-process manager per app

This avoids IPC for a single app, but separate app processes would each own a
different view of the desktop. Combining all apps into one process would discard
WinAnd's per-app ART/process model and complicate process-global JNI, linker,
signal, and native-library state. This does not meet the multi-app desktop goal.

### B. Port the full AOSP system server and Shell

This is the closest source-level port, but `system_server`, WindowManager Shell,
SurfaceFlinger, InputDispatcher, and their Android service dependencies are not
currently runnable as a Windows system stack. Porting them all is a much larger
project than desktop windowing and would not itself provide Windows D3D
presentation. This design does not choose a full system-server port.

### C. Shared out-of-process Android desktop authority — proposed

Keep app processes separate. Extend the existing per-installation broker into
the Android task/window/display authority, implementing the Android Binder and
parcel contracts needed by the supported desktop behaviors. Add a desktop
shell/presentation host that owns the visible desktop session and DirectComposition
tree. App processes keep ART and their Activities; the broker owns task and
window state; the shell owns desktop presentation and user-facing shell chrome.
Map Android task/window/surface/input operations through these contracts rather
than treating an Activity bitmap as a complete window.

This keeps WinAnd's execution model and creates one authority for tasks across
apps. It adds process boundaries, but the existing Section/Event transport and
shared graphics resources keep image payloads out of serialized IPC.

## Proposed architecture

### Android state and services

The broker maintains versioned records for displays, desktop sessions, tasks,
Activity stacks, windows, bounds, windowing modes, z-order, focus, visibility,
and lifecycle ownership. App Binder requests such as launch, resize, focus,
reorder, minimize, and task/window queries update this state through validated
transactions. Shell requests use the same task/window operations. The broker
notifies affected app and shell clients with bounded state changes.

The AOSP-compatible service boundary must include the subset needed for
`IActivityTaskManager`, `IWindowManager`, `IWindowSession`, `WindowOrganizer`,
and task organizer behavior. Transaction IDs, typed objects, Binder handles,
and parcel layouts are pinned to and tested against the staged Android framework
revision. Unsupported calls fail explicitly.

### Desktop shell and native presentation

The desktop host represents a Windows monitor as an Android display session.
It owns the shell/taskbar and a DirectComposition visual per Android task
surface. Shell actions become task/window transactions; they do not mutate
Activity fields or invoke View callbacks directly. The broker reports bounds,
focus, visibility, and mode changes to the app process, which applies Android
window lifecycle/configuration changes and produces the next buffer.

The first implementation milestone targets one desktop session on one selected
Windows display, with multiple tasks inside it. The end-state includes
simultaneous sessions on multiple Windows displays and moving tasks between
them without changing task identity or surface ownership. The protocol carries
display IDs from the start.

Tasks remain distinct from processes. Multiple tasks for one package are
supported when Android launch modes and the app's multi-instance policy allow
them; task identity and Activity-stack rules remain Android-owned. They do not
require one Windows process per visible task.

### Surfaces, frames, and input

GPU mode uses Android's `SurfaceControl`/BLAST/`IGraphicBufferProducer` contract
with D3D11-shareable buffers and explicit GPU synchronization. The desktop host
imports the buffer and composes it into the task's visual. It must not use
`Bitmap.getPixels`, map the frame to CPU memory, or copy pixels through the
broker. Software mode uses bounded shared frame sections and retains the
existing Bitmap fallback.

The framework engine contract now defines a V3 task-surface boundary beside
the existing V1/V2 tables: `WinAndTaskSurfaceV3` carries one borrowed
D3D11 texture, task ID, generation, and dimensions, while
`WinAndTaskFrameV3` identifies a completed shared-texture frame by task,
generation, dimensions, DXGI format, and sequence. This is a contract and
test-fixture boundary only at this stage; the production ART engine still
publishes GPU frames through the existing single-window
`CompositionBackBuffer` path until the desktop host consumes V3 surfaces.
The V3 format is not a BufferQueue, gralloc replacement, or fence protocol.

Win32 input first identifies the Android display and task, then reaches that
task's Android input channel and ViewRoot input stages. Each input event carries
the target display/window identity and a monotonically increasing sequence.
Resize and density changes update Android configuration and relayout before
the app's next presented frame. App-created secondary windows and popups are
separate window records and surfaces, not another Activity bitmap painted into
the primary task.

### IPC and shared-memory safety

Use the existing per-runtime identity and SID boundary for named Sections,
Events, and queue mutexes in the private namespace. The Section protocol is
versioned and uses fixed-size, bounded records; no guest pointer or unvalidated
offset crosses a process boundary. Map each direction with the least access it
needs, and never retain a pointer into a mapped client record after releasing
its synchronization guard.

- Synchronous Binder calls use one bounded request/reply mailbox per client.
  The client cannot overwrite another client's mailbox.
- Asynchronous input and state notifications use bounded per-client queues
  whose head, tail, and slot ownership are protected by a documented Windows
  mutex in the same private namespace. Keep the critical section limited to
  claiming a slot, copying a bounded record, and updating queue state. Use a
  timeout; a stalled or abandoned client cannot hold up the broker forever.
- Use private-namespace Events as doorbells. They wake a waiting receiver;
  they are not queue counters or locks. The receiver acquires the mutex and
  re-checks queue state after every wake, so a signal cannot be mistaken for a
  record. No thread spins while waiting for another process.
- Do not use a lock-free ring buffer in the initial protocol. Explicit mutex
  ownership avoids concurrent index updates and partially published records;
  bounded queues provide backpressure. Mouse-move records can be coalesced;
  key/button transitions are retained or report backpressure.
- Every record has a version, size, sequence, and type. The broker copies a
  bounded record into private memory before parsing it, validates lengths,
  ownership, command permissions, and sequence state, then acts only on the
  validated copy. Malformed, stale, replayed, or out-of-range messages are
  rejected.
- A client slot is bound to a live process handle and runtime identity. Process
  exit retires its tasks, windows, queues, and surface handles and wakes pending
  callers with a failure result.
- If a mutex is abandoned, the receiver treats the associated queue as
  untrusted, validates its bounded metadata, discards incomplete records, and
  reinitializes or retires the client slot. Mutex discipline prevents races
  among conforming peers; it is not a security boundary against a process that
  deliberately writes malformed shared data. Broker parsing always operates
  on a bounded private copy and validates it before acting.
- Keep the current Section/Event transport available as the fallback while
  measuring any optimized transport. Shared-memory access is not itself a
  security boundary; validate every client request and use least-access object
  permissions.

### Independent configuration

The following are separate policy dimensions, not a single `desktop` switch:

| Dimension | Proposed choices | Scope |
| --- | --- | --- |
| Desktop windowing | fullscreen / freeform / Android desktop session | user or display profile |
| Shell | Android-style taskbar and controls / minimal host shell | user profile |
| Tiling | enabled / disabled | user or display profile |
| Multiple desktops | enabled / disabled | user profile |
| Multi-display | enabled / disabled | user profile |
| App process model | per-app process (default); other modes only if semantics remain valid | installation/profile |
| IPC transport | Section + Event + mutex (documented default) | runtime profile |
| Input route | Android InputChannel / explicit compatibility fallback | runtime profile |
| Surface transport | shared D3D11 texture / software shared buffer | renderer/session |
| Renderer | ANGLE D3D11 / software | per app |
| Display scale | display-derived DPI / configured scale | display profile |
| Persistence | session-only / restore task bounds and desktop state | user profile |

Configuration validation rejects combinations whose dependencies are not
implemented. For example, GPU mode requires a native-window producer and shared
GPU surface path; it cannot silently claim GPU presentation while using Bitmap
readback. In-process multi-app task management is not offered as a valid mode
unless the process/runtime model is separately redesigned and tested.

## Latency and performance targets

The Section + Event path uses documented Windows APIs and avoids the CPU cost
and index/ownership hazards of a spinning lock-free ring. The mutex is held
only while updating bounded queue state; Events keep idle receivers asleep.
The transport is expected to have low latency, but the exact cost depends on
Windows scheduling and contention. Benchmark the actual broker protocol on
supported Windows machines instead of treating third-party microbenchmarks as
a WinAnd promise.

Measure separately: IPC round-trip p50/p95/p99, host-input-to-Android-dispatch,
Android-dispatch-to-buffer-ready, buffer-ready-to-present, CPU cost, and dropped
or coalesced events. At 60 Hz, one display interval is 16.67 ms. IPC should not
add a full frame of queueing: control and input delivery must be asynchronous,
bounded, and coalesced where semantics permit. GPU mode must show zero CPU
readbacks/copies of rendered pixels.

## Compatibility and rollout

- Keep the current single-window software launch available as a named
  compatibility profile while the Android task/window path is implemented.
- Keep the Breezy launcher first-frame, search click, Activity transition, and
  changed-frame gates passing at every milestone. The known interaction
  `doFrame` failure is an existing open defect and must be fixed before it can
  become a passing phase boundary.
- Enable Android desktop session behavior only when its required task,
  surface, input, and shell capabilities are present. Report the selected mode
  and a clear startup failure if required capabilities are missing.
- Keep package formats, app process launch contracts, and AOT preparation
  unchanged unless a separate reviewed design requires a migration.

## Milestones and acceptance gates

1. **Restore the baseline:** pass the existing full CTest suite and Breezy
   first-frame/interaction gates before replacing the current compatibility
   route.
2. **Task/display authority:** add tested display, task, Activity-stack, and
   window state; route launches and same-process Activity transitions through
   it. Prove two independent app tasks retain separate identities and state.
3. **Section/Event protocol (60%):** implemented for desktop state/input
   records. The per-client Section queue, mutex, request/event/backpressure
   Events, sequence and payload validation, pointer-move coalescing, and
   cross-process failure tests pass. Framework input and task calls still need
   to use it; Binder's separate request/reply mailbox remains in place.
4. **Android surfaces and input:** implement WindowSession/SurfaceControl,
   BLAST/producer, InputChannel and configuration changes. Verify the software
   path first with pointer capture loss, resize, focus, wheel, keyboard, and
   IME cases.
5. **Desktop shell:** show multiple independent tasks, taskbar activation,
   move/resize, maximize/minimize/restore, close, z-order, and persisted
   bounds. Verify Activity lifecycle and saved state across each operation.
6. **GPU and compatibility settings:** implement ANGLE/D3D11 shared surfaces,
   fences, multiple-window composition, and independent configuration choices;
   keep software rendering available. Verify zero CPU readback in GPU mode.
7. **Release gate:** run the complete documented Windows Debug CTest suite,
   Breezy regression tests, multi-app desktop integration tests, IPC latency
   benchmarks, and failure/restart tests for broker, shell, app, and GPU device.

Each milestone updates the README, support guide, roadmap, and affected design
pages with completion estimates and evidence from tests that actually ran.

## References

- [Android 16 desktop-windowing announcement](https://android-developers.googleblog.com/2025/06/developer-preview-enhanced-android-desktop-experiences-connected-displays.html?m=1)
- [AOSP desktop-windowing documentation](https://source.android.com/docs/core/display/desktop-windowing?hl=en)
- [Android 16 `DesktopModeHelper`](https://android.googlesource.com/platform/frameworks/base/+/android16-release/services/core/java/com/android/server/wm/DesktopModeHelper.java)
- [WinAnd NT namespace and Binder design](2-nt-namespace-binder.md)
- [WinAnd interactive rendering and GPU design](3-interactive-rendering-and-gpu-presentation.md)
- [Microsoft file-mapping IPC](https://learn.microsoft.com/en-us/windows/win32/ipc/interprocess-communications)
- [Microsoft interlocked operations across processes](https://learn.microsoft.com/en-us/windows/desktop/Sync/interlocked-variable-access)
- [Microsoft private namespaces](https://learn.microsoft.com/en-us/windows/win32/sync/object-namespaces)
