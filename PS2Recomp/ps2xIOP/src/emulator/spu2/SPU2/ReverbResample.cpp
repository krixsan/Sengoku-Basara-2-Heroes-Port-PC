// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/GSVector.h"
#include "SPU2/defs.h"

#ifdef __wasm_simd128__
#include <wasm_simd128.h>
#endif

MULTI_ISA_UNSHARED_START

static constexpr u32 NUM_TAPS = 39;
// 39 tap filter, the 0's could be optimized out
static constexpr std::array<s16, 48> filter_down_coefs alignas(32) = {
	-1,
	0,
	2,
	0,
	-10,
	0,
	35,
	0,
	-103,
	0,
	266,
	0,
	-616,
	0,
	1332,
	0,
	-2960,
	0,
	10246,
	16384,
	10246,
	0,
	-2960,
	0,
	1332,
	0,
	-616,
	0,
	266,
	0,
	-103,
	0,
	35,
	0,
	-10,
	0,
	2,
	0,
	-1,
};

static constexpr std::array<s16, 48> make_up_coefs()
{
	std::array<s16, 48> ret = {};

	for (u32 i = 0; i < NUM_TAPS; i++)
	{
		ret[i] = static_cast<s16>(std::clamp<s32>(filter_down_coefs[i] * 2, INT16_MIN, INT16_MAX));
	}

	return ret;
}

static constexpr std::array<s16, 48> filter_up_coefs alignas(32) = make_up_coefs();

s32 __forceinline ReverbDownsample_reference(V_Core& core, bool right)
{
	int index = (core.RevbSampleBufPos - NUM_TAPS) & 63;
	s32 out = 0;

	for (u32 i = 0; i < NUM_TAPS; i++)
	{
		out += core.RevbDownBuf[right][index + i] * filter_down_coefs[i];
	}

	out >>= 15;

	return clamp_mix(out);
}

#ifdef __wasm_simd128__
// ps2recomp: WebAssembly SIMD version of the reference filter (same result: 16x16->32 bit products
// summed in 32 bits). The taps array is padded to 48 with zeros, so 6 x 8 lanes cover it.
static __forceinline s32 Dot48(const s16* samples, const s16* coefs)
{
	v128_t acc = wasm_i32x4_splat(0);
	for (int i = 0; i < 48; i += 8)
		acc = wasm_i32x4_add(acc, wasm_i32x4_dot_i16x8(wasm_v128_load(samples + i), wasm_v128_load(coefs + i)));
	return wasm_i32x4_extract_lane(acc, 0) + wasm_i32x4_extract_lane(acc, 1) +
		   wasm_i32x4_extract_lane(acc, 2) + wasm_i32x4_extract_lane(acc, 3);
}
#endif

s32 ReverbDownsample(V_Core& core, bool right)
{
#ifdef __wasm_simd128__
	const int index = (core.RevbSampleBufPos - NUM_TAPS) & 63;
	return clamp_mix(Dot48(&core.RevbDownBuf[right][index], filter_down_coefs.data()) >> 15);
#else
	// ps2recomp: portable filter (PCSX2 uses SSE/AVX here).
	return ReverbDownsample_reference(core, right);
#endif
}

StereoOut32 __forceinline ReverbUpsample_reference(V_Core& core)
{
	int index = (core.RevbSampleBufPos - NUM_TAPS) & 63;
	s32 l = 0, r = 0;

	for (u32 i = 0; i < NUM_TAPS; i++)
	{
		l += core.RevbUpBuf[0][index + i] * filter_up_coefs[i];
		r += core.RevbUpBuf[1][index + i] * filter_up_coefs[i];
	}

	l >>= 15;
	r >>= 15;

	return {clamp_mix(l), clamp_mix(r)};
}

StereoOut32 ReverbUpsample(V_Core& core)
{
#ifdef __wasm_simd128__
	const int index = (core.RevbSampleBufPos - NUM_TAPS) & 63;
	return {clamp_mix(Dot48(&core.RevbUpBuf[0][index], filter_up_coefs.data()) >> 15),
		clamp_mix(Dot48(&core.RevbUpBuf[1][index], filter_up_coefs.data()) >> 15)};
#else
	// ps2recomp: portable filter (PCSX2 uses SSE/AVX here).
	return ReverbUpsample_reference(core);
#endif
}

MULTI_ISA_UNSHARED_END
