#pragma once

#include <cassert>
#include <cstdlib>
#include "InitSeg.h" // OC_INIT_SEG + the engine-wide static-init ordering table

// Mark the definition of a type forward-declared in a *.fwd.ixx, and its out-of-line member definitions.
// Clang (Linux) needs the global-module attachment; see Linux/Linux.cmake.
#define OC_FWD_ATTACH
#define OC_FWD_ATTACH_BEGIN
#define OC_FWD_ATTACH_END

#define OC_NOINLINE __declspec(noinline)
#define OC_FORCEINLINE __forceinline

#ifdef NDEBUG
    #undef assert
    #define assert(expression) ((void)sizeof(expression))
#endif