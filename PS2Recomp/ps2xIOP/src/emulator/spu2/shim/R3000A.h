// ps2recomp: the IOP clock the SPU2 reads (set from Spu2::advanceTo and before each register access).
#pragma once
#include "common/Pcsx2Defs.h"

struct psxRegisters
{
	u64 cycle;
};
extern psxRegisters psxRegs;

// Host pointer to IOP physical memory (2 MB, mirrored).
u8* iopPhysMem(u32 addr);
