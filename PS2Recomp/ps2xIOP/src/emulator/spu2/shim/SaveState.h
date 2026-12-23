// ps2recomp: savestates are not supported; declarations for spu2.h only.
#pragma once
#include "common/Pcsx2Defs.h"

enum class FreezeAction
{
	Load,
	Save,
	Size,
};

struct freezeData
{
	int size;
	u8* data;
};
