# Third-party notices

## LLVM Project, LLDB and lldb-dap (21.1.8)

- Upstream: https://github.com/llvm/llvm-project
- Release: https://github.com/llvm/llvm-project/releases/tag/llvmorg-21.1.8
- License: Apache License 2.0 with LLVM Exceptions (`Apache-2.0 WITH LLVM-exception`).
- Copyright: LLVM Project contributors; see the release-specific license and copyright notices.

The WinAnd build fetches the official Windows x64 release archive with a pinned
SHA-256 and stages it under `devtools/bin/llvm`. The original WinAnd broker
uses the included `lldb-dap.exe` as its private worker. LLVM is not modified
or linked into WinAnd by this integration. The exact LLVM, LLDB and Clang
license texts are downloaded from the pinned tag with independently pinned
hashes and copied to `llvm/licenses`. Other upstream files and notices in the
archive are preserved. This patch contains original integration code, not the
binary distribution itself.

## CPython embedded Windows runtime (3.10.11)

- Upstream: https://www.python.org/downloads/release/python-31011/
- License: Python Software Foundation License Version 2 and bundled notices.
- Copyright: Python Software Foundation and other contributors.

The official x64 embeddable archive supplies the Python 3.10 DLL and standard
library required by the pinned LLVM binaries. The build verifies its SHA-256,
stages its runtime files only in `llvm/bin`, and preserves the complete upstream
`LICENSE.txt` in `llvm/licenses/CPython-LICENSE.txt`. WinAnd does not install a
system interpreter. The upstream embeddable archive may also contain Microsoft
runtime binaries and other dependencies; preserve and review their terms.
CPython 3.10.11 is the last upstream 3.10 release with Windows binary installers;
it does not contain subsequent security-only source releases. Treat this pin as
an interim compatibility dependency and upgrade LLDB/CPython together before
shipping a production distribution.

## JADX (1.5.3)

- Upstream: https://github.com/skylot/jadx
- Release: https://github.com/skylot/jadx/releases/tag/v1.5.3
- License: Apache License 2.0 (`Apache-2.0`), [license text](licenses/Apache-2.0.txt).
- Copyright: Skylot and contributors; see upstream `LICENSE` and `NOTICE`.

The build stages the pinned upstream distribution under `devtools/bin/jadx`
by default. The exact release `NOTICE` is downloaded and hash-checked; the
upstream LICENSE and archive contents are preserved. WinAnd's original Java
helper uses public JADX APIs to produce read-only reconstructed source indexes.
The JADX process requires a compatible separately supplied Java runtime/JDK.
JDB, DDMLib, ADB and a JDK are not bundled by this patch.

## Redistribution policy

Top-level LLVM and JADX licenses do not describe all dependencies. JADX's
upstream NOTICE, for example, includes dual-licensed EPL/LGPL components and
other third-party notices. The original WinAnd code is not copied from these
components. They run in separate processes. Preserve all applicable notices,
review the exact distributions' transitive dependencies and fulfill their
license obligations before shipping a combined binary release. This patch
provides build-time staging, not a completed legal audit or authorization to
redistribute every dependency. Prefer permissive licenses and avoid incorporating
strong-copyleft code into WinAnd.
