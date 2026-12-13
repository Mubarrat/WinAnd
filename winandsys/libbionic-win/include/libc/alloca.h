#pragma once
/* WinAnd alloca: stack allocation via compiler builtin (_alloca on MSVC host). */
#ifdef _MSC_VER
#include <malloc.h>
#define alloca(size) _alloca(size)
#else
#define alloca(size) __builtin_alloca(size)
#endif
