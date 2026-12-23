// ps2recomp: the SPU2 DMA channels' address registers (IOP DMA 4 = core 0, DMA 7 = core 1).
// IopMemory loads MADR at each transfer start and reads MADR back as the SPU2 advances it.
#pragma once
#include "common/Pcsx2Defs.h"

extern u32 HW_DMA4_MADR;
extern u32 HW_DMA4_TADR;
extern u32 HW_DMA7_MADR;
extern u32 HW_DMA7_TADR;
