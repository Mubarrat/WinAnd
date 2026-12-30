# Per-runtime NT namespace and Binder IPC

## Status

Percentages are engineering-completeness estimates for the stated scope, not
test-pass rates.

**Overall implementation estimate: 65%.** WinAndSys starts a user-mode broker lazily when
guest code opens a Binder device. Windows tests cover Android 17 kernel Parcel
headers and Service AIDL return objects, ServiceManager registration and
lookup, cross-process synchronous transactions with Binder object translation,
process disconnect cleanup, and Binder death notices. The broker implements
the SurfaceComposer display-event connection and transfers its BitTube socket
descriptors through Binder FD objects. `ISurfaceComposer.createConnection()`
and a limited `ISurfaceComposerClient.createSurface()` path return broker-owned
client/layer Binder identities; no compositor state or buffer producer is
created. A DevTools launch now passes framework
JNI registration without the previous `NativeDisplayEventReceiver` null-VM
crash: direct ART startup binds the created VM into AOSP
`AndroidRuntime::mJavaVM`. SurfaceComposer BitTube descriptors now use the
AOSP `BINDER_TYPE_FD` value, and DevTools confirms that both descriptors are
imported and the guest issues `requestNextVsync`. Database initialization now
passes the earlier SQLite lock failure. The optional AndroidX
`ProcessLifecycleInitializer` is skipped because provider discovery is
unavailable; the remaining four Startup initializers complete. Breezy
Weather's Activity is created and resumed, and the Win32 DirectComposition
host window opens. Each app's config selects the renderer through
`"graphics": { "renderer": "gpu" }` or `"software"`. The default is GPU;
software is selected when no GPU backend is available, or when the app config
explicitly selects software. The manual JSONC config can inherit from a parent
chain. Saving updates the requested value in place while retaining the
document's comments, structure, encoding, and indentation; newly created
configs use tabs. The current build has no Android EGL/GLES-to-D3D surface
bridge, so GPU requests select the Bitmap software path. The `art_interaction`
gate launches the location-search Activity, presents a changed software frame,
and records a newer post-input Choreographer `doFrame`. A host wake bug let the
Looper worker consume a notification intended for the frame worker because
they shared a condition variable with different predicates; frame requests
and acknowledgements now wake all waiters. The interaction gate passed three
consecutive runs in its then-current configuration. The latest documented
full Windows Debug CTest run, on 2026-12-16, passed 73/78; the README records
the distinct source-only result.
The renderer constructs `ViewRootImpl`, obtains its `AttachInfo`, and
dispatches DecorView attachment before drawing into a software Canvas. This
fallback reads Bitmap pixels to CPU memory and uploads them to D3D. It does not
use the normal Android WindowManager/Surface pipeline. A permission-dialog
attach previously logged `DeadSystemException` during display-listener
registration. DevTools showed an `IDisplayManager` transaction 7 carrying the
callback/event-mask request; the broker now returns the AIDL success header for
transaction 7 as well as 4 and 5, with a regression test. The Breezy click gate
verifies the location-search Activity, a changed presented frame, and a newer
post-input `doFrame`; native Android `InputChannel` and attached
`SurfaceControl` support remain absent.
ART startup, main-Looper pumping, input callbacks, and software drawing execute
on a dedicated Android runtime thread; the native host queues Win32 events and
frame requests and presents uploaded frames on its window thread. Once D3D has
copied the current software frame to the swap-chain back buffer, the host
releases the borrowed Android pixel buffer before waiting for the vsynced
`Present(1)` call. The V2 host requests subsequent frames after presentation;
the broker supplies one synthetic display-vsync event per AIDL
`requestNextVsync` call, with no unsolicited ticks. Native Android
`InputChannel` transport remains incomplete. The runtime samples Choreographer
frame timestamps before the first main-Looper wait; advancing `doFrame`
diagnostics after dispatch are not currently observed. Win32 mouse, wheel,
keyboard, text, and IME events are
translated to Activity input callbacks; loss of mouse capture sends Android
`ACTION_CANCEL` so a pressed view is not left stuck. The Breezy Weather click
gate passes through `ViewRootImpl.processRawInputEvent`. The runtime emits
one structured `app.input.dispatched` event per event kind, including whether
the Android dispatch method reported the event handled. Direct Android
GPU rendering and complete display/window support also remain unimplemented.

| Area | Current state |
| --- | --- |
| Guest Binder device | `libbionic-win.dll` accepts the three Binder device paths, answers `BINDER_VERSION` and supported startup configuration ioctls, maps a read-only 1 MiB section, and sends bounded `BINDER_WRITE_READ` records to the broker. |
| Content service | **40% implemented.** The per-runtime `content` service decodes the AOSP `IContentService` observer registration and unregistration transactions with typed Parcel values and returns normal AIDL replies. Observer subscriptions are not retained, and provider change notifications are not delivered. |
| Binder command handling | The broker validates a supported subset of x86-64 `BC_*` command sizes and object offsets. Handle 0 supports descriptor and PING transactions plus `getService`, `checkService`, `getService2`, `checkService2`, `addService`, `listServices`, `registerForNotifications`, `unregisterForNotifications`, and `isDeclared`. Notification callbacks are retained per caller and receive `IServiceCallback.onRegistration` when a matching service is registered. Unknown services return null. Other handles route synchronous transactions to their owning Windows process; Binder and handle objects are translated at process boundaries. Registered death recipients receive `BR_DEAD_BINDER`, and failed peers return `BR_DEAD_REPLY`. SurfaceComposer creates per-caller client Binder identities and limited null-parent layer identities; it does not maintain compositor state or create a producer. Binder FD objects are implemented for the SurfaceComposer BitTube channel; general descriptor transfer and the remaining ServiceManager methods are unsupported. AIDL one-way dispatch does not emit a reply header. The current service subset also answers `IWindowManager.hideTransientBars`, `setRecentsVisibility`, and `hasNavigationBar` at their declared AOSP transaction numbers, plus an empty `IActivityManager.getHistoricalProcessExitReasons` list. These are explicit compatibility replies, not a complete `system_server` implementation. |
| Shared transport | Binder uses a versioned per-runtime control Section plus per-client request/reply Section and Events. Desktop state/input now also has a fixed-size per-client Section queue protected by a named mutex, with request/event and backpressure Events, generation-bound object names, sequence and payload validation, pointer-move coalescing, and broker-retained replies under event-queue backpressure. Cross-process tests cover ordering, concurrent senders, full queues, abandoned mutexes, and client exit. The broker exits after five seconds without attached clients; a later client elects and starts a replacement broker. |
| App configuration and graphics policy | Implemented in the existing per-app JSONC config. A valid `--config <file>` overrides automatic discovery; otherwise the working-directory app config takes precedence over the config beside the app, and its `parent` chain supplies inherited values. Saving changes only the selected string value and preserves comments and existing formatting. New config files use tabs. `graphics.renderer` accepts `gpu` or `software` and defaults to `gpu`; unavailable GPU support falls back to software. |
| Android native linker namespaces | **70% implemented** in `libbionic-win.dll` and the ART bridge. Namespace creation/linking and `android_dlopen_ext` are routed through the active runtime backend; isolated namespace search roots translate guest `/mnt/<drive>/...` paths to host paths, exported system/APEX namespaces are supported, and linked SONAMEs are restricted to declared links. Backend registration is process-wide so ART worker threads can use it, while `dlerror()` state remains thread-local. Other Android namespace flags and permitted absolute paths beyond the supported guest-drive mapping are not fully implemented. |
| App data and SQLite file locks | App data is package-scoped under `%LOCALAPPDATA%\\WinAnd\\data\\<package>` by default, or under `WINAND_DATA\\<package>` when set. Startup creates `files`, `cache`, `code_cache`, `databases`, `no_backup`, and `shared_prefs` before building the app context. `ApplicationInfo.dataDir` is `/data/user/0/<package>`, and the VFS maps it through the configured data mount. `realpath()` translates canonical host paths back to their guest mount when the target remains within that mount, preventing host `/mnt/<drive>` aliases from leaking into app data paths. Bionic `open` accepts `O_LARGEFILE`, `O_NOFOLLOW`, `O_CLOEXEC`, and `O_DIRECTORY`; `F_SETLK`/`F_SETLKW` use process-scoped Windows byte-range locks. `F_GETLK` currently reports no conflict because Windows does not expose the conflicting Linux lock owner/type through this backend. DevTools confirms WorkManager and Breezy Weather database initialization pass the previous lock failure. |
| Observed startup and rendering state | The latest documented full Windows Debug CTest run, on 2026-12-16, passed 73/78. `art_interaction` passed in that run and launches Breezy Weather's location-search Activity, presents a changed software frame, and records a newer post-input Choreographer `doFrame`. The first-frame, JIT, AOT, GPU interaction, and Binder gates failed in that run. DecorView attachment still uses a constructed `ViewRootImpl`'s `AttachInfo`, bypassing the normal `WindowManager`/`Surface` pipeline. The broker's WindowSession still supplies no native InputChannel. |
| Runtime identity and private namespace | Implemented in the `winandsys_ipc` C++ support target: it resolves the directory path, derives the SHA-256 alias, creates/opens a user-SID private namespace, and writes/verifies RuntimeInfo. Namespace initialization is deferred until the guest first opens `/dev/binder`, `/dev/hwbinder`, or `/dev/vndbinder`. |
| Out-of-process broker | **80% implemented.** Release builds install `winandsys.exe`; Binder open starts or attaches to one broker for the selected runtime, registers a client slot, and uses bounded Section/Event request and reply records. Broker startup, per-runtime isolation, parent/child exchange, service registry, peer transaction, Binder object transfer, peer death, and death notifications have Windows tests. Crash recovery during broker initialization and concurrent Binder dispatch have not been verified. |
| APK Activity launch | **55% implemented.** Packaged builds retain package ID, launcher Activity, and AndroidX Startup initializer names; startup extracts APKs, creates the app class loader, invokes the app component factory hook, creates package-scoped app data directories, and creates an app `ContextImpl` and Application object. AndroidX Startup completes four initializers after skipping `ProcessLifecycleInitializer`. Breezy Weather's launcher Activity is created and resumed; a software DecorView frame is uploaded to the Win32 host window. Direct Android GPU rendering, real Android `WindowManager`/`Surface` integration, display-listener reliability, continued frame scheduling, and live input remain incomplete. |

The design is driven by the observed service lookup and by the requirement for
IPC between Android apps running in separate Windows processes. It also allows
an authorized Windows desktop client to send a launch intent or URI to an
already running Android app.

## Goals and boundaries

- Keep each packaged app in its own Windows process and ART instance.
- Provide cross-process Android Binder transport for processes that select the
  same WinAndSys installation.
- Provide an on-demand, per-installation broker process as the Binder transport
  and initial ServiceManager authority. The broker runs without elevation or a
  kernel driver.
- Reuse Windows NT Sections and Events for shared payloads and wakeups.
- Let a Windows host client join the same per-runtime IPC domain using the
  current user's permissions.
- Keep synchronization explicit and local to queues, connections, and broker
  state. Do not add a process-global lock to the runtime DLL.
- Preserve the binary AOT preparation format and the existing package and
  launch contracts.

The broker is stateful while it is running: it owns the active service table,
Binder node ownership, and process liveness records. “Stateless runtime” here
means that app processes do not depend on a hidden in-process global registry
or persistent machine-wide service. Broker state is volatile and can be
rebuilt when a later client starts a new broker. Android services that are not
implemented still need explicit behavior; transport alone does not emulate
the Android framework.

This is a same-user IPC facility, not an Android permission sandbox. Guest code
inherits the Windows rights of its launching process. A SID-scoped namespace
prevents unrelated users from joining by default, but does not isolate apps
running as the same user.

## Runtime identity and private namespace

### Canonical identity

The client and broker derive the same namespace prefix from the selected
WinAndSys directory:

1. Open the directory and obtain its final path with
   `GetFinalPathNameByHandleW`, so ordinary relative paths and reparse-point
   aliases resolve consistently.
2. Normalize separators and Windows path prefixes without changing the
   underlying UNC identity. Apply a documented, locale-independent
   case-normalization rule before hashing. Encode the normalized path as
   UTF-16LE without a terminating NUL.
3. Hash those bytes using Windows CNG SHA-256 and use the lowercase hexadecimal
   digest in the prefix `WinAndSys_<64-hex-digest>`.
4. Create or open the private namespace using a boundary descriptor containing
   the current user SID. Set an explicit namespace/object DACL for that user;
   the boundary descriptor is not a replacement for access-control policy.

This identifies the canonical path string, not the underlying volume/file ID:
two hard links may yield separate identities. Reject paths that cannot be
represented by the agreed normalization and metadata limits. Keep the
namespace name stable across client and broker versions.

Windows private-namespace objects are named as
`<alias-prefix>\\<object-name>`. A process must retain its private-namespace
handle while it needs to open new objects in that namespace. Closing that
handle prevents later `OpenPrivateNamespaceW` calls from succeeding, but
already opened object handles can continue to operate. Therefore participating
clients and the broker retain namespace handles for their active sessions;
object handles and mapped views are closed on every teardown path. The design
does not assume that closing the namespace handle immediately destroys every
named object. See Microsoft's [Object Namespaces](https://learn.microsoft.com/en-us/windows/win32/sync/object-namespaces)
documentation.

### RuntimeInfo validation

The first client creates or opens a versioned `RuntimeInfo` Section in the
private namespace. The Section stores a fixed header and the canonical path
used to derive the prefix. A 4 KiB record is retained only if the supported
path limit is explicitly bounded to fit; otherwise use a checked variable-size
Section. Do not truncate a path.

When an existing prefix is opened, compare the stored path with the caller's
canonical path using an exact Windows ordinal, case-insensitive comparison.
The SHA-256 hash is a practical namespace key, not mathematical proof of
uniqueness. The path comparison detects a hash collision or normalization
mismatch and the client fails closed. Namespace lookup is bounded by the
fixed object name; comparing the path itself takes time proportional to its
length, not constant time.

## Broker process and client attachment

The broker is a normal user-mode executable staged with WinAndSys. A client
that needs Binder or intent IPC:

1. Resolves the selected runtime directory and opens the namespace. The
   runtime does not create these objects during ordinary startup. If this
   is the first process, it creates the namespace; if another client won the
   creation race, it opens the existing namespace with the same boundary and
   alias prefix.
2. Opens the broker control Section and readiness Event.
3. If no control Section exists, starts `winandsys.exe` from the same
   installation's `bin` directory. The executable receives the canonical
   runtime directory as `--runtime-dir` and publishes a versioned readiness
   record through the Section and Event. Concurrent clients wait for this
   bounded startup handshake.
4. Verifies the broker protocol version and RuntimeInfo path before attaching.
   The client retains process, Section, and Event handles in a Binder
   descriptor-owned lease.

The broker is per runtime identity and is shared by clients running under the
same Windows user boundary. It does not need a Windows service, administrator
rights, or machine-wide installation. Clients and broker use RAII-owned
handles and bounded waits. Each client claims one of 32 process-owned channel
slots; the broker retires slots when their process exits and shuts down after
five seconds with no clients. Shutdown uses a shared stopping state and
rechecks the slot table before exit, so an arriving client either attaches
before shutdown or waits for the old process to exit and starts a replacement
under a shared launcher election. Startup failure returns an I/O error from
Binder open.

Broker startup uses a shared control Section, an interlocked launcher election,
and a bounded readiness Event wait. Tests verify repeated attachment, a
Section/Event round trip from a child process, command validation, isolation
between runtime paths, idle shutdown, and restart after idle shutdown. Recovery
from termination during initialization and broader concurrent crash recovery
still need explicit coverage.

## Cross-process message transport

### Configured worker processes

The broker loads enabled executable registrations from the installation's
`services` directory. It owns each worker's job and keeps running while
workers are alive, even without attached Binder clients. This supervisor
launches processes. Binder node registration and service lookup are separate
protocol work.

### Intent handoff

For an ordinary launcher invocation, the runtime entry called by the stub
queries the desktop broker before loading Bionic, creating a window, or
mapping guest bundles. A successful reply reports the owner PID in the
event's `code` field; `client_id` still identifies the recipient. The
launcher looks for that process's visible WinAnd host window, asks Windows
to restore or foreground it if possible, and returns success without
booting a second guest. Broker unavailability keeps the existing launch
path. New task registration is still done by the ART bridge, not by this
probe. Argument-bearing launches do not use the preflight reuse path.

The Intent queue and Binder component delivery below remain a design,
not a capability of the existing-instance query.

Each running package registers a versioned endpoint in the namespace:

- `pkg.<validated-package-name>.ring`: a Section containing a bounded,
  versioned queue of intent records.
- `pkg.<validated-package-name>.wake`: an auto-reset Event used as a doorbell.

Intent records include a length, sequence number, request kind, payload
encoding, and protocol version. Producers validate sizes and reject malformed
or full-queue writes; consumers acknowledge records before the queue slot is
reused. Package names are validated from package metadata and are never
concatenated from unchecked input into kernel object names.

A subsequent `winand_stub.exe` launch first attaches to the broker and checks
for a live package endpoint. When one exists it enqueues the launch intent,
signals the Event, and exits without creating another ART VM. If there is no
live endpoint, normal process startup continues and the new process registers
one. The sub-millisecond handoff target is a performance goal, not a guarantee;
measure it from stub entry through broker acknowledgement under a defined warm
host and queue-load scenario.

A Windows desktop client may use a small documented client API to submit the
same intent record to the broker. The broker validates the package and routes
the request to its endpoint. This is how ordinary Windows applications can
participate; they do not open or modify the guest process's memory directly.

### Shared queue rules

The initial implementation should use fixed-size queue metadata and bounded
payload slots in Sections. Specify producer/consumer topology per endpoint
before choosing SPSC or MPSC. If multiple Windows clients can submit to one
package, the queue is MPSC and needs interprocess-safe atomic reservation,
sequence publication, and acknowledgement. Windows Interlocked operations
and memory barriers must define the protocol; do not assume that an arbitrary
C++ library mutex or condition variable is process-shared. Events only wake a
waiter; the queue state remains authoritative, so coalesced or repeated event
signals cannot lose messages.

## Binder driver backend

Transport version 2 copies the Parcel bytes and object-offset table for
`BC_TRANSACTION` and `BC_REPLY` into the request Section. The broker validates
their ranges and object positions, translates `BINDER_TYPE_BINDER` and
`BINDER_TYPE_HANDLE` records for the destination process, and dispatches
transactions to the owning process. The service registry and transaction
queues live in volatile broker memory.

`libbionic-win.dll` continues to expose the Android `/dev/binder` descriptor
API. Its descriptor is a client endpoint to the broker, not the broker itself.
The broker acts as ServiceManager handle 0 and routes supported peer calls;
the interface is not a complete Linux Binder driver emulation.

The broker implements this currently tested command subset:

- `BINDER_VERSION`: report the supported 64-bit Binder protocol version.
- Driver configuration ioctls: accept supported options and return an
  explicit unsupported error for unknown options.
- `BINDER_WRITE_READ`: bounded command parsing, ServiceManager handle 0,
  synchronous `BR_TRANSACTION`/`BR_REPLY` routing, null lookup results,
  `BR_DEAD_REPLY`, and death notification request/clear/done events.
- Binder objects: translate local Binder and remote handle records and their
  offsets between process-local namespaces. Binder file descriptors and other
  object types are rejected; complete refcount/acquire/release semantics are
  not implemented.
- Broker mappings: the guest receives a read-only 1 MiB mapping for the
  expected driver setup, while transaction transport uses the broker's bounded
  Section/Event records. This is not the kernel Binder mmap ring buffer, and
  the guest mapping does not yet implement kernel buffer allocation/free
  semantics.
- Unsupported ioctl and command values return an explicit error. The broker
  consumes several looper and reference commands as compatibility no-ops;
  this must not be interpreted as full driver semantics.

The implemented ServiceManager slice handles legacy and Android 17 lookup,
registration, and listing. It does not implement every Android
`IServiceManager` method, lazy-service behavior, notifications, dump-priority
filtering, or authorization policy. `IDisplayManager` now answers the subset
observed during system-context creation; a functioning Binder transport by
itself does not implement Android services or windows.

### Typed AIDL dispatch and built-in services

The broker's built-in services use a small C++20 Binder engine split
across `include/winand/binder/`: `FixedString` and AIDL method/interface
descriptors, compile-time duplicate transaction checks, a sorted compile-time
service-name map and transaction dispatch table, bounds-checked Parcel
reading, reply writing, and CRTP `AidlService` dispatch. The dispatcher verifies
the interface token, reads
declared argument tuples, emits the AIDL no-exception word, invokes typed
handlers, and serializes the declared result type. A service states each
transaction handler once as a named function, for example
`std::optional<DisplayInfo> GetDisplayInfo(int32_t display_id)`, and registers
it in a `methods` tuple with its transaction code:
`method<1, &BuiltinDisplayManager::GetDisplayInfo>`. Argument and return types
come from the handler signature, so no descriptor list is repeated; oneway
methods use `oneway` registration and must return `void`. Transactions without
a registered handler fall through to an optional `HandleRaw` escape hatch for
hand-written parcel handling. Services that need binder-handle translation,
recorded object offsets, or broker context keep their explicit long reply
signatures instead of the typed pattern. The `methods` tuple must be resolved
at first dispatch, not at class scope, because instantiating the detection
while the derived class is incomplete would cache an empty method set.

The broker has one compile-time `BuiltinServiceRegistry` mapping service names
to reply function pointers. A service lookup installs that handler in the
runtime's broker state, and transaction dispatch calls it through one common
path; adding a built-in does not add another per-service node flag or dispatch
branch. The shared `commands.hpp` defines the supported x86-64 Binder ioctl,
`BC_*`, and `BR_*` values with consteval Linux `_IOC` field packing, typed
payload layouts, and compile-time size/value checks. FourCC object tags and the
`SYST` Parcel token are likewise named constants. Broker and Bionic transport
parsers derive command payload lengths from the encoded values and reject
unknown commands before consuming their payload.

Reply serialization supports wire primitives, strings, optionals, vectors,
semantic null markers, and aggregates with an explicit `ForEachField`
structured-binding adapter. C++20 does not provide general aggregate
reflection; `DisplayInfo` and `OverlayProperties` currently have adapters, so
an arbitrary aggregate is not automatically serializable without one.
`IDisplayManager` implements the subset observed during context startup,
including display info and IDs, UID presence, preferred color/mode, HDR output
types, and overlay support. `IPackageManager` decodes typed `ComponentName`
arguments for activity-info, service-info, and component-enabled-state
lookups. Its component-enabled-settings list still uses the raw compatibility
hook because the current Parcel reader does not decode that Parcelable list.
The AOSP `ILocaleManager` read subset returns an empty app locale list and the
Windows user's system locale using the AOSP `LocaleList` Parcelable encoding;
locale mutations and override configurations are unsupported. `ISensorServer`
reports empty sensor lists, matching a host with no Android sensor devices.
The `IActivityManager` subset covers the observed ContentProvider, IntentSender,
and permission-check transactions; its null provider/sender and denied
permission results are explicit because WinAnd has no provider registry,
PendingIntent registry, or Android permission database yet.
`INotificationManager` handles deletion and creation of notification
channels/groups; `IPackageManager`, `IActivityClientController`,
`IJobScheduler`, and `IConnectivityManager` have their current built-in
subsets in separate service files. `IJobScheduler` cancellation and the
primitive pending-job queries use typed descriptors. Empty map, list, and
`ParceledListSlice` replies also use typed methods and explicit wire types.
`ParcelWriter` writes UTF-16 terminators at the Android Parcel width and aligns
subsequent values correctly, including consecutive strings. The JobScheduler
raw hook is limited to `JobInfo`/`JobWorkItem` Parcelable inputs and observer
Binder objects. Other service raw hooks remain for opaque Parcelable or
Binder-object arguments not yet modeled by the typed Parcel reader. These are
limited compatibility handlers, not complete or fully validated AIDL
implementations.
`IActivityTaskManager.getActivityClientController` retains a specialized reply
path because the returned Binder handle requires an object-offset table. These
services implement only a subset of the full Android service or window
system.

The IPC protocol must validate every offset, length, object type, handle, and
shared-memory range before dereferencing it. Malformed guest commands return
the corresponding Binder error or terminate that client connection; they
must not corrupt the broker or another app's queue. Binder payloads and
references are process-local guest addresses and must be translated through
registered mappings rather than copied as trusted host pointers.

## Lifecycle, concurrency, and failure behavior

- Broker records contain process IDs plus process handles opened with
  `SYNCHRONIZE`; a reused numeric PID must not be treated as the old process.
- The broker detects client disconnect or exit, retires its registered
  services and nodes, responds to pending callers with `BR_DEAD_REPLY`, and
  emits `BR_DEAD_BINDER` for registered recipients. Full reference counting and
  `linkToDeath` race equivalence with the Linux kernel driver remain open.
- Client disconnect, broker shutdown, and crash recovery are explicit protocol
  transitions. Waits are cancellable and bounded; no loader thread should hang
  forever because a service is absent.
- Broker internal synchronization is permitted, but must be scoped to its
  connection tables and queues. The runtime DLL should not add one global lock
  around all guest IPC. Lock-free behavior is claimed only for measured and
  tested queue operations.
- The broker and all clients use the same protocol version and canonical
  runtime identity. Mismatch fails attachment with a useful log.
- Keep diagnostic messages free of full user paths where privacy matters;
  expose the selected runtime hash and broker state instead.

## Implementation location and stages

The `winandsys/winandsys/CMakeLists.txt` builds the internal `winandsys_ipc`
static support library, the out-of-process `winandsys.exe` broker, and their
tests. Public interfaces live under `winandsys/winandsys/include/`;
implementations live under `winandsys/winandsys/src/`. Release installation
places the broker at `winandsys/bin/winandsys.exe`. `libbionic-win.dll` links
the support code and lazily acquires a broker lease when a Binder device is
opened. Do not put IPC code in the AOT preparer or package parser.

Implement in reviewable steps:

1. **Namespace and identity:** implemented; canonical path helper, SHA-256
   alias, SID boundary, explicit ACLs, versioned RuntimeInfo, and same-user
   cross-process tests are in the module. Namespace creation is lazy.
2. **Broker bootstrap (80%):** per-runtime process
   start/attach, readiness handshake, idle shutdown, restart after idle exit,
   and path isolation work. Crash recovery during startup and structured
   diagnostics remain.
3. **Intent endpoint:** bounded Section/Event queue, package endpoint
   registration, warm relaunch handoff, and a Windows client API.
4. **Binder transport (65%):** covered for the supported
   command subset. Remaining work includes file-descriptor object transfer,
   complete reference accounting, missing driver commands and ioctls, and
   multithread dispatch stress coverage.
5. **Framework milestone (30%):** typed built-in display
   service handlers now answer the observed system-context queries. Add the
   remaining display/window services, lifecycle dispatch, and app-specific
   services from runtime traces.

Each stage's estimate must be revised only when its stated evidence changes.

Android app data uses the same host root as the Bionic `/data/user/0` and
`/data/data` mounts: `WINAND_DATA`, or `%LOCALAPPDATA%\WinAnd\data` when the
variable is unset. The runtime creates the package directory and its standard
children before `Application.onCreate()`. It fails startup if neither root is
available rather than placing Java data under the temporary native-library
directory, which is not mounted at `/data`.

## Verification plan

Add Windows CTest fixtures that exercise the actual broker and clients in
separate processes:

1. Two different canonical WinAndSys paths create isolated namespaces; two
   clients for one path share objects. A deliberately mismatched RuntimeInfo
   record is rejected.
2. Two clients race broker startup. The test covers creator termination,
   stale initialization state, broker restart, and namespace handles kept open
   by existing clients.
3. A packaged-app stub and an already running package exchange a URI/intent
   through the Section/Event queue. Test multiple simultaneous producers,
   full queue, malformed message, and absence of a running endpoint.
4. A guest-like client and broker round-trip `BINDER_VERSION`, ServiceManager
   handle-0 lookup, one peer transaction/reply, peer exit, and death notice.
5. Malformed Binder buffer lengths, offsets, object references, and unsupported
   commands are rejected without hanging or affecting another connection.
6. A host Windows client sends an intent to the same endpoint through the
   documented API and receives a bounded acknowledgement.

Measure warm intent handoff latency and broker transaction latency under
defined test conditions. Do not publish the `<1 ms` target as achieved until
the Windows measurements and failure-path tests are recorded.
