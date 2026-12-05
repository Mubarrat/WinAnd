# WinAndSys Binder broker implementation plan

## Goal

Turn the lazily started per-runtime `winandsys.exe` process into a real
cross-process Binder broker, with a Bionic driver façade and tests that launch
the broker through the Developer Tools adapter.

## Boundaries

- Keep the broker out of process and scoped to one canonical WinAndSys path.
- Use versioned Sections and Events for client registration, requests, replies,
  and wakeups; do not add JSON or Python intermediaries.
- Implement and test Binder command framing, client lifecycle, generic
  transaction routing, and the handle-0 ServiceManager protocol.
- Return explicit Binder errors for services or commands not implemented by
  WinAnd; transport support does not imply that Android framework services or
  Activity rendering exist.
- Preserve current namespace, package, and runtime startup contracts.

## Tasks

1. Add a versioned shared-memory protocol with bounds-checked request/reply
   records and tests for malformed/truncated records and sequence handling.
2. Extend broker leases to register process-owned Binder channels and release
   them safely; add multi-process attachment, concurrent-client, and broker
   exit tests.
3. Implement the broker event loop and Binder command decoder. Route supported
   transactions to the owning client, return protocol errors for dead or
   unknown nodes, and handle context-manager/ServiceManager calls explicitly.
4. Replace the Bionic `BINDER_WRITE_READ` stub with request submission and
   reply collection; connect Binder mmap to the validated per-client shared
   buffer and implement the supported driver ioctls.
5. Run protocol and runtime tests through the Developer Tools adapter, then
   update the design page, roadmap, README, and support guide to report the
   implemented boundary and remaining Android service limitations.

## Verification

Build `winandsys`, `winandsys_tests`, and `libbionic-win`; run the new broker
and Binder fixtures through `winand_devtools_adapter.exe`; run focused CTest
coverage for pure protocol validation; inspect `git diff --check` and all
affected documentation before reporting results.
