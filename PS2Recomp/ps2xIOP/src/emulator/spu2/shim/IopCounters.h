// ps2recomp: PCSX2 shortens the IOP's next counter event so a SPU2 DMA finishes on time. Here the
// IOP advances the SPU2 every ~1024 IOP cycles, so these only exist for CounterUpdate() to compile.
#pragma once
#include "common/Pcsx2Defs.h"

struct psxCounter
{
	u64 startCycle;
	s32 deltaCycles;
};
extern psxCounter psxCounters[8];
extern s32 psxNextDeltaCounter;
extern u64 psxNextStartCounter;
