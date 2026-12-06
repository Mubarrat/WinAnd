# Per-runtime NT namespace and Binder IPC

## Status

**Partially implemented.** WinAndSys starts a user-mode broker lazily when
guest code opens a Binder device. The broker now registers bounded per-client
Section/Event channels and validates a subset of the x86-64 Binder command
stream. Handle 0 answers the liveness probe and reports the
`android.os.IServiceManager` interface descriptor. It returns null results
for the supported legacy and Android 17 ServiceManager lookup calls. It does
not route transactions to peer processes or provide Android services.

| Area | Current state |
| --- | --- |
| Guest Binder device | `libbionic-win.dll` accepts the three Binder device paths, answers `BINDER_VERSION` and supported startup configuration ioctls, maps a read-only 1 MiB section, and sends bounded `BINDER_WRITE_READ` records to the broker. |
| Binder command handling | The broker validates known x86-64 `BC_*` command sizes. Synchronous handle-0 PING receives `BR_TRANSACTION_COMPLETE` and an empty `BR_REPLY`; `getService`, `checkService`, `getService2`, and `checkService2` receive a null service reply. Other targets receive `BR_DEAD_REPLY`. Peer nodes, service registration, death notifications, and real Android services are not implemented. |
| Shared transport | Implemented as a versioned per-runtime control Section plus per-client Section and request/reply Events. Each client has a bounded request/reply slot; the broker checks client process liveness and exits after five seconds without attached clients. A later client safely elects and starts a replacement broker. This is transport plumbing, not complete Binder IPC. |
| Observed startup blocker | The latest Breezy Weather trace reports a null `IServiceManager` proxy when `DisplayManagerGlobal` calls `getService2`. The broker’s current handle-0 null-service reply does not yet provide the display service required for system-context creation. |
| Runtime identity and private namespace | Implemented in the `winandsys_ipc` C++ support target: it resolves the directory path, derives the SHA-256 alias, creates/opens a user-SID private namespace, and writes/verifies RuntimeInfo. Namespace initialization is deferred until the guest first opens `/dev/binder`, `/dev/hwbinder`, or `/dev/vndbinder`. |
| Out-of-process broker | Partially implemented. Release builds install `winandsys.exe`; Binder open starts or attaches to one broker for the selected runtime, registers a client slot, and uses bounded Section/Event request and reply records. Broker startup, per-runtime isolation, parent/child exchange, and Binder command decoding have Windows tests. Crash recovery and full multi-thread Binder dispatch are not implemented. |
| APK Activity launch | Not implemented end to end. Loading prepared application ELF libraries does not provide Java class loading, application JNI registration, Android services, or an Activity host. |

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
`BC_TRANSACTION` and `BC_REPLY` into the request Section. The broker checks
their ranges before processing the command. Binder object translation and
dispatch to the process that owns a service are still pending.

`libbionic-win.dll` continues to expose the Android `/dev/binder` descriptor
API. Its descriptor is a client endpoint to the broker, not the broker itself.
The current Section/Event protocol validates and transports command records;
it does not yet implement the shared Binder object namespace or forward
transactions between app processes.

The broker is intended to own the ServiceManager registry represented by
Binder handle 0. It still needs to implement the Android x86-64 Binder wire protocol, including
validated `BINDER_WRITE_READ` buffers, command parsing, transaction data and
object offsets, node/reference ownership, replies, death notifications, and
thread wakeups. Required driver behavior includes:

- `BINDER_VERSION`: report the supported 64-bit Binder protocol version.
- Driver configuration ioctls: accept supported options and return an
  explicit unsupported error for unknown options.
- `BINDER_WRITE_READ`: currently consumes a bounded subset of write commands
  and returns `BR_TRANSACTION_COMPLETE` plus `BR_DEAD_REPLY` for unregistered
  transactions. It does not yet produce `BR_REPLY`, `BR_TRANSACTION`, or
  `BR_DEAD_BINDER` for live nodes.
- Binder mmap: provide the guest's Binder command/reply area with validated
  size and lifetime. Keep it separate from inter-process transport Sections
  unless the wire protocol and ownership model prove direct sharing safe.

The first vertical slice should support ServiceManager registration and
lookup (`getService`, `checkService`, and the necessary reply semantics) and
route a transaction from one guest process to another. Unknown services must
produce a defined null/error result rather than a permanent wait. Reaching
`ActivityThread.getSystemContext()` additionally requires the display service
behavior used by `DisplayManagerGlobal`; a functioning Binder transport by
itself does not implement that Android service.

The IPC protocol must validate every offset, length, object type, handle, and
shared-memory range before dereferencing it. Malformed guest commands return
the corresponding Binder error or terminate that client connection; they
must not corrupt the broker or another app's queue. Binder payloads and
references are process-local guest addresses and must be translated through
registered mappings rather than copied as trusted host pointers.

## Lifecycle, concurrency, and failure behavior

- Broker records contain process IDs plus process handles opened with
  `SYNCHRONIZE`; a reused numeric PID must not be treated as the old process.
- The broker detects client exit, retires its nodes and references, signals
  waiting peers, and emits `BR_DEAD_BINDER` for registered death recipients.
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
2. **Broker bootstrap:** partially implemented; per-runtime process
   start/attach, readiness handshake, idle shutdown, restart after idle exit,
   and path isolation work. Crash recovery during startup and structured
   diagnostics remain.
3. **Intent endpoint:** bounded Section/Event queue, package endpoint
   registration, warm relaunch handoff, and a Windows client API.
4. **Binder transport:** per-process endpoints, validated command/reply
   handling, Binder handle and death semantics, and peer-to-peer transactions.
5. **Framework milestone:** ServiceManager lookup plus the minimal display
   service behavior needed for system context, followed by app-specific
   service work driven by traces.

Each stage retains explicit partial status until its tests pass on Windows.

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
