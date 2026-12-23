// ps2recomp: force-included before every PCSX2 SPU2 source (see CMakeLists.txt). PCSX2's
// common definitions the SPU2 code relies on, on top of the DEV9 shim's types.
#pragma once

#include "common/Pcsx2Defs.h"
#include "common/Assertions.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#ifndef _MSC_VER
#define __forceinline __attribute__((always_inline, unused))
#define __noinline __attribute__((noinline))
#endif

static constexpr bool IsDevBuild = false;

#ifndef pxAssume
#define pxAssume(cond) ((void)0)
#endif
#ifndef jNO_DEFAULT
#define jNO_DEFAULT \
	default:        \
		break;
#endif
