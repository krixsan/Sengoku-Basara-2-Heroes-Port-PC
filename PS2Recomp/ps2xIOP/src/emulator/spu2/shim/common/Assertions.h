// ps2recomp: minimal stand-in for PCSX2's common/Assertions.h (assertions are no-ops).
#pragma once

#include "common/Console.h"

#define pxAssert(cond) ((void)0)
#define pxAssertMsg(cond, msg) ((void)0)
#define pxAssertRel(cond, msg) ((void)0)
#define pxFail(msg) ((void)0)
