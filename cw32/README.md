# cw32

`cw32` is a static library target exposed to other CMake targets as
`cw32::cw32`.

## Directory layout

- `include/` is the public API boundary. A header at
  `include/cw32/widget.hpp` is consumed as `#include <cw32/widget.hpp>`.
  This directory is exported to dependents and its headers are registered in
  the target's `HEADERS` file set.
- `src/` is the implementation boundary. C and C++ translation units here are
  compiled into the static library; headers here are private to `cw32` and are
  not installed or exported to dependents.

Keep matching paths aligned when a public API has an implementation, for
example `include/cw32/widget.hpp` with `src/cw32/widget.cpp`. The implementation
should include its public header using the same consumer-style path. Put
implementation-only headers beside their implementation under `src/`; do not
put them in `include/` or expose the `src/` include root to consumers.

Other CMake targets should link `cw32::cw32` rather than adding these include
directories themselves. This keeps the public/private boundary enforced by the
target.

The source lists are globbed recursively with CMake reconfiguration enabled,
so adding a source or public header triggers CMake to refresh the target.
