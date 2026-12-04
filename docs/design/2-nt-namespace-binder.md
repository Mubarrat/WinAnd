# Per-runtime NT namespace and Binder IPC

## Status

**Planned.** This document defines a proposed Windows user-mode IPC design for
apps using the same WinAndSys installation. It does not describe implemented
Binder transactions or a running broker.

| Area | Current state |
| --- | --- |
| Guest Binder device | `libbionic-win.dll` accepts `/dev/binder`, answers `BINDER_VERSION`, accepts startup configuration ioctls, and maps a read-only 1 MiB section. |
| Binder transactions | `BINDER_WRITE_READ` returns `ENOSYS`. No Binder node, reference, reply, death-notification, or ServiceManager transaction implementation exists. |
| Observed startup blocker | The latest Breezy Weather trace reached `ActivityThread` construction and waited in `ServiceManager.getService()` during `DisplayManagerGlobal` initialization. |
| NT namespace and broker | Not implemented. `winandsys/winandsys/CMakeLists.txt` is currently empty; the parent build includes this directory, which is the intended home for the broker and shared IPC code. |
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

1. Resolves the selected runtime directory and opens the namespace. If this
   is the first process, it creates the namespace; if another client won the
   creation race, it opens the existing namespace with the same boundary and
   alias prefix.
2. Opens the broker control Section and readiness Event.
3. If no ready broker exists, starts the broker from that exact runtime's
   directory. Broker startup uses a versioned shared control Section with an
   atomic initialization state, plus a readiness Event, to coordinate
   simultaneous clients. It must handle creator crashes and stale `starting`
   state; a named mutex or an unbounded wait is not the recovery mechanism.
4. Verifies the broker protocol version and RuntimeInfo path before attaching.
5. Registers its process identity and per-connection queue, then monitors the
   broker and peer process handles for termination.

The broker is per runtime identity and is shared by clients running under the
same Windows user boundary. It does not need a Windows service, administrator
rights, or machine-wide installation. Clients and broker use RAII-owned
handles and bounded waits. If startup fails, an app receives a diagnostic
error instead of waiting indefinitely in a framework service lookup.

Broker election and recovery are a design requirement that must be proven by
multi-process tests. `CreateFileMappingW` creation/open races, shared atomic
publication, broker crashes during initialization, and namespace-handle
lifetime all need explicit coverage before the broker is considered reliable.

## Cross-process message transport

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

`libbionic-win.dll` continues to expose the Android `/dev/binder` descriptor
API. Its descriptor is a client endpoint to the broker, not the broker itself.
The broker implements the shared Binder object namespace and forwards
transactions between app processes.

The broker initially owns the ServiceManager registry represented by Binder
handle 0. It must implement the Android x86-64 Binder wire protocol, including
validated `BINDER_WRITE_READ` buffers, command parsing, transaction data and
object offsets, node/reference ownership, replies, death notifications, and
thread wakeups. Required driver behavior includes:

- `BINDER_VERSION`: report the supported 64-bit Binder protocol version.
- Driver configuration ioctls: accept supported options and return an
  explicit unsupported error for unknown options.
- `BINDER_WRITE_READ`: consume bounded write commands and return complete
  read commands such as `BR_TRANSACTION_COMPLETE`, `BR_REPLY`,
  `BR_TRANSACTION`, and `BR_DEAD_BINDER` when applicable.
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

The current `winandsys/winandsys/CMakeLists.txt` is empty. Proposed code
belongs in this C++20 module, with public client interfaces under
`winandsys/winandsys/include/` and implementation under
`winandsys/winandsys/src/`. Add the broker executable and module to the
existing Windows CMake targets; do not put IPC code in the AOT preparer or
package parser.

Implement in reviewable steps:

1. **Namespace and identity:** canonical path helper, SID boundary, explicit
   ACLs, RuntimeInfo validation, versioning, and handle-lifetime tests.
2. **Broker bootstrap:** per-runtime process start/attach, protocol handshake,
   crash recovery, and diagnostics.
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
