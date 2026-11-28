#pragma once

/* Windows x64 uses 32-bit longs and little-endian IEEE doubles. All
 * calls into this private copy of gdtoa are serialized by the wrapper. */
#define IEEE_8087
#define Long int
#define INFNAN_CHECK
#define __BEGIN_HIDDEN_DECLS
#define __END_HIDDEN_DECLS
#define PROTO_NORMAL(symbol)
