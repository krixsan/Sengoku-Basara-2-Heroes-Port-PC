// ps2recomp: one instruction set only (PCSX2's non-multi-ISA definitions).
#pragma once
#define MULTI_ISA_COMPILE_ONCE 1
#define MULTI_ISA_UNSHARED_START namespace isa_native {
#define MULTI_ISA_UNSHARED_END }
#define MULTI_ISA_UNSHARED_IMPL using namespace isa_native
#define MULTI_ISA_DEF(...) namespace isa_native { __VA_ARGS__ }
#define MULTI_ISA_SELECT(fn) (isa_native::fn)
