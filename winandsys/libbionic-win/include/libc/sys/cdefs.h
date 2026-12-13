#pragma once
/* WinAnd: minimal sys/cdefs.h compatibility shim for guest headers. */
#ifndef __BEGIN_DECLS
#define __BEGIN_DECLS
#endif
#ifndef __END_DECLS
#define __END_DECLS
#endif
#ifndef __noreturn
#define __noreturn __attribute__((noreturn))
#endif
