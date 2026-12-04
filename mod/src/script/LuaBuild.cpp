// Builds the vendored Lua 5.4 (mod/lua) into the mod, compiled as C++ so that
// Lua errors are C++ exceptions and unwind our code safely (no longjmp).
// Same approach as Lua's own onelua.c, minus the io/os/package/debug libraries
// and the stand-alone interpreter.

// clang-format off
#include "../../lua/lprefix.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c
#include "../../lua/luaconf.h"

// keep Lua's internal symbols private to this file
#undef LUAI_FUNC
#undef LUAI_DDEC
#undef LUAI_DDEF
#define LUAI_FUNC static
#define LUAI_DDEC(def) /* empty */
#define LUAI_DDEF static

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif

// core
#include "../../lua/lzio.c"
#include "../../lua/lctype.c"
#include "../../lua/lopcodes.c"
#include "../../lua/lmem.c"
#include "../../lua/lundump.c"
#include "../../lua/ldump.c"
#include "../../lua/lstate.c"
#include "../../lua/lgc.c"
#include "../../lua/llex.c"
#include "../../lua/lcode.c"
#include "../../lua/lparser.c"
#include "../../lua/ldebug.c"
#include "../../lua/lfunc.c"
#include "../../lua/lobject.c"
#include "../../lua/ltm.c"
#include "../../lua/lstring.c"
#include "../../lua/ltable.c"
#include "../../lua/ldo.c"
#include "../../lua/lvm.c"
#include "../../lua/lapi.c"

// auxiliary + the safe standard libraries
#include "../../lua/lauxlib.c"
#include "../../lua/lbaselib.c"
#include "../../lua/lmathlib.c"
#include "../../lua/lstrlib.c"
#include "../../lua/ltablib.c"
#include "../../lua/lutf8lib.c"

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on
