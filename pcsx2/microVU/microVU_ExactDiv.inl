/* VU Exact Divide's model call, shared by the x86 and arm64 recompilers:
 * exactDivBuf[0..2] in (Fs, Ft, op: 0 DIV, 1 SQRT, 2 RSQRT, 3 ESQRT,
 * 4 ERSQRT, 5 ERCPR), the result out in exactDivBuf[0] and the D/I flags
 * in divFlag (the EFU ops leave those alone).
 *
 * The divider model is a 25-step serial chain, and games ask it the same
 * questions again and again (a perspective divide or a normalizing RSQRT
 * per vertex by the same w or length): a direct-mapped cache of the last
 * results per VU, keyed by the op and the operands it reads, answers most
 * of them (Ridge Racer V: 63 % of VU1's DIVs, half the model's time).
 * An entry keeps the result and the flags; tag 0 marks an empty slot.
 * The model is a pure function, so the cache can never disagree with it
 * and needs nothing in a savestate. VU0 and VU1 each have their own, so
 * a VU1 on its own thread shares nothing.
 *
 * This is C the recompilers call from the middle of a block: it may use
 * any caller-saved register, vector ones included, and the call sites
 * save accordingly. */
#define MVU_EXACTDIV_CACHE_BITS 10

typedef struct mVUexactDivEntry
{
	u32 a, b, r;
	u32 tag; /* op + 1, 0 = empty */
	u32 flag;
} mVUexactDivEntry;

static mVUexactDivEntry s_mvu_exactdiv_cache[2][1u << MVU_EXACTDIV_CACHE_BITS];

static void mVUexactDivModel(u32 vu, u32* buf, u32* div_flag)
{
	/* only DIV and RSQRT read Fs */
	const u32 op = buf[2];
	const u32 a  = (op == 0 || op == 2) ? buf[0] : 0u;
	const u32 b  = buf[1];
	mVUexactDivEntry* e = &s_mvu_exactdiv_cache[vu & 1u][
		((a * 0x9E3779B1u) ^ (b * 0x85EBCA77u) ^ (op * 0xC2B2AE3Du)) >> (32 - MVU_EXACTDIV_CACHE_BITS)];
	ps2f_u64 r;
	u32 flag;

	if (e->tag != op + 1u || e->a != a || e->b != b)
	{
		r = (op == 0) ? ps2f_div(a, b)
		  : (op == 1) ? ps2f_sqrt(b)
		  : (op == 2) ? ps2f_rsqrt(a, b)
		  : (op == 3) ? ps2f_esqrt(b)
		  : (op == 4) ? ps2f_ersqrt(b)
		              : ps2f_ercpr(b);
		flag = (r & PS2F_IV) ? divI : ((r & PS2F_DZ) ? divD : 0);
		/* RSQRT of a negative root is I as well, -0 included (beside its
		 * D), which the model loses by dropping the sign before its sqrt
		 * (VUops.c _vuRSQRT) */
		if (op == 2 && (b & 0x80000000u))
			flag |= divI;
		e->a    = a;
		e->b    = b;
		e->r    = ps2f_raw(r);
		e->flag = flag;
		e->tag  = op + 1u;
	}
	buf[0] = e->r;
	if (op < 3)
		*div_flag = e->flag;
}
