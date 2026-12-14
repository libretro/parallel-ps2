#include <string.h>

#include "Global.h"

#include "../GS/gs_vector.h"

#define NUM_TAPS 39
/* 39 tap filter, the 0's could be optimized out */
SPU2_ALIGN(32) static const s16 filter_down_coefs[48] = {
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

/* The up coefficients: the down coefficients doubled and clamped */
SPU2_ALIGN(32) static const s16 filter_up_coefs[48] = {
	-2,
	0,
	4,
	0,
	-20,
	0,
	70,
	0,
	-206,
	0,
	532,
	0,
	-1232,
	0,
	2664,
	0,
	-5920,
	0,
	20492,
	32767,
	20492,
	0,
	-5920,
	0,
	2664,
	0,
	-1232,
	0,
	532,
	0,
	-206,
	0,
	70,
	0,
	-20,
	0,
	4,
	0,
	-2,
};

/*
 * Reverb resampling is a 39-tap symmetric FIR (filter_down_coefs /
 * filter_up_coefs, Q15) converting between the core rate and the reverb rate.
 * The SPU2 evaluates it in 16 bits throughout, so the SIMD paths below are
 * the authoritative implementations: every tap is a rounding fixed-point
 * multiply (mul16hrs), and the sums are taken with saturation.
 *
 * Where that saturation bites is worth knowing. A lane of the tap
 * accumulator collects coefficients i, i+8, ... i+32, and the widest of
 * those eight groups reaches 16384 -- half of full scale -- so the adds16
 * chain cannot clamp for this coefficient set. The hadds16 folds that
 * follow can and regularly do, since the last of them carries the whole
 * filter, whose absolute coefficient sum is about 1.45x unity.
 *
 * A naive full-precision scalar accumulate, i.e.
 *
 *     s32 out = 0;
 *     for (i = 0; i < NUM_TAPS; i++)
 *         out += RevbDownBuf[right][index + i] * filter_down_coefs[i];
 *     out = clamp(out >> 15);
 *
 * reads more clearly but is NOT bit-exact: rounding once at the end rather
 * than per tap, and folding without the clamp, puts it up to 6 LSB away. It
 * is therefore intentionally not kept as a callable "reference". The SSE and
 * AVX paths are bit-identical to each other, and so is the NEON one.
 */


static __fi s32 ReverbDownsample_sse(V_Core *core, bool right)
{
	union gs_v4i_view out;
	gs_vec4i acc;
	const s16 *buf = &core->RevbDownBuf[right][(core->RevbSampleBufPos - NUM_TAPS) & 63];

	/* Written out rather than looped: the accumulator chain saturates, so
	 * the order has to stand, and a loop here costs the four multiplies
	 * their overlap. */
#define TAP(k) gs_v4i_mul16hrs(gs_v4i_loadu(&buf[k]), \
                               gs_v4i_load(&filter_down_coefs[k]))
	acc = TAP(0);
	acc = gs_v4i_adds16(acc, TAP(8));
	acc = gs_v4i_adds16(acc, TAP(16));
	acc = gs_v4i_adds16(acc, TAP(24));
	acc = gs_v4i_adds16(acc, TAP(32));
#undef TAP

	acc = gs_v4i_hadds16(acc, acc);
	acc = gs_v4i_hadds16(acc, acc);
	acc = gs_v4i_hadds16(acc, acc);

	out.v = acc;
	return out.i16[0];
}

s32 MULTI_ISA_NAME(ReverbDownsample)(V_Core *core, bool right)
{
	return ReverbDownsample_sse(core, right);
}

/*
 * Upsample counterpart of the FIR above (filter_up_coefs = filter_down_coefs*2,
 * the 2x gain compensating for zero-stuffing). Same reasoning as the downsample
 * comment: the SIMD paths below are the hardware-faithful, saturating
 * implementation; a full-precision scalar accumulate would not be bit-exact.
 */


static __fi StereoOut32 ReverbUpsample_sse(V_Core *core)
{
	union gs_v4i_view lo, ro;
	gs_vec4i lacc, racc;
	StereoOut32 ret;
	const int index = (core->RevbSampleBufPos - NUM_TAPS) & 63;
	const s16 *lbuf = &core->RevbUpBuf[0][index];
	const s16 *rbuf = &core->RevbUpBuf[1][index];

#define TAP(b, k) gs_v4i_mul16hrs(gs_v4i_loadu(&(b)[k]), \
                                  gs_v4i_load(&filter_up_coefs[k]))
	lacc = TAP(lbuf, 0);
	racc = TAP(rbuf, 0);
	lacc = gs_v4i_adds16(lacc, TAP(lbuf, 8));
	racc = gs_v4i_adds16(racc, TAP(rbuf, 8));
	lacc = gs_v4i_adds16(lacc, TAP(lbuf, 16));
	racc = gs_v4i_adds16(racc, TAP(rbuf, 16));
	lacc = gs_v4i_adds16(lacc, TAP(lbuf, 24));
	racc = gs_v4i_adds16(racc, TAP(rbuf, 24));
	lacc = gs_v4i_adds16(lacc, TAP(lbuf, 32));
	racc = gs_v4i_adds16(racc, TAP(rbuf, 32));
#undef TAP

	lacc = gs_v4i_hadds16(lacc, lacc);
	lacc = gs_v4i_hadds16(lacc, lacc);
	lacc = gs_v4i_hadds16(lacc, lacc);

	racc = gs_v4i_hadds16(racc, racc);
	racc = gs_v4i_hadds16(racc, racc);
	racc = gs_v4i_hadds16(racc, racc);

	lo.v = lacc;
	ro.v = racc;
	ret.Left  = lo.i16[0];
	ret.Right = ro.i16[0];
	return ret;
}

StereoOut32 MULTI_ISA_NAME(ReverbUpsample)(V_Core *core)
{
	return ReverbUpsample_sse(core);
}
