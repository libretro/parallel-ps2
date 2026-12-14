/* pgs_util.c against the C++ it replaces (pgs_util_reference.h): the write
 * masks of every format; the block mask of every format for every rect of
 * blocks a page has, from every base block; and on random and edge inputs
 * the page rects of copies, the effective texture extents, the potential
 * feedback of a texture onto the frame and depth buffers, and the two
 * parallelogram predicates -- right-angled triangles built on purpose, Q
 * of 0, NaN and infinity among the floats. Every result must match. */
#include "pgs_util_reference.h"
#include "pgs_util.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

static uint64_t s_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static uint64_t rnd64(void) { return ((uint64_t)rnd() << 32) | rnd(); }
static float rnd_float(void)
{
	switch (rnd_n(8))
	{
	case 0: return 0.0f;
	case 1: return -0.0f;
	case 2: return NAN;
	case 3: return INFINITY;
	default: return (float)((int)rnd_n(2048) - 1024) / (float)(1 + rnd_n(16));
	}
}

static const uint32_t s_psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH,
	PSMZ32, PSMZ24, PSMZ16, PSMZ16S };
static uint32_t rnd_psm(void) { return rnd_n(4) ? s_psms[rnd_n(sizeof(s_psms) / sizeof(s_psms[0]))] : rnd_n(64); }

static unsigned s_fails, s_checks;
#define CHECK(cond, ...) do { s_checks++; if (!(cond) && s_fails++ < 10) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

template <typename T> static T from_bits(uint64_t b)
{
	T t;
	memcpy(&t, &b, sizeof(t));
	return t;
}

/* Attributes as an affine function of position (exact in integers and
 * in these floats), so that a parallelogram's two halves agree */
struct affine
{
	int32_t u0, ux, uy, v0, vx, vy;
	float s0, sx, sy, t0, tx, ty;
	float q, fog;
	uint32_t z, rgba;
};

static void rnd_affine(affine *a)
{
	a->u0 = (int32_t)rnd_n(1024); a->ux = (int32_t)rnd_n(5) - 2; a->uy = (int32_t)rnd_n(5) - 2;
	a->v0 = (int32_t)rnd_n(1024); a->vx = (int32_t)rnd_n(5) - 2; a->vy = (int32_t)rnd_n(5) - 2;
	a->s0 = (float)rnd_n(64); a->sx = (float)((int)rnd_n(5) - 2) / 16.0f; a->sy = (float)((int)rnd_n(5) - 2) / 16.0f;
	a->t0 = (float)rnd_n(64); a->tx = (float)((int)rnd_n(5) - 2) / 16.0f; a->ty = (float)((int)rnd_n(5) - 2) / 16.0f;
	a->q = rnd_n(4) ? 1.0f + (float)rnd_n(8) : rnd_float();
	a->fog = rnd_float();
	a->z = rnd();
	a->rgba = rnd();
}

static void set_vertex(VertexPosition *p, VertexAttribute *at, int32_t x, int32_t y, const affine *a)
{
	memset(p, 0, sizeof(*p));
	memset(at, 0, sizeof(*at));
	p->pos.x = x;
	p->pos.y = y;
	p->z = a->z;
	at->q = a->q;
	at->fog = a->fog;
	at->rgba = a->rgba;
	at->uv.x = (uint16_t)(a->u0 + a->ux * x + a->uy * y);
	at->uv.y = (uint16_t)(a->v0 + a->vx * x + a->vy * y);
	at->st.x = a->s0 + a->sx * (float)x + a->sy * (float)y;
	at->st.y = a->t0 + a->tx * (float)x + a->ty * (float)y;
}

static void bbox(const VertexPosition *pos, int32_t *lo, int32_t *hi)
{
	lo[0] = std::min(pos[0].pos.x, std::min(pos[1].pos.x, pos[2].pos.x));
	lo[1] = std::min(pos[0].pos.y, std::min(pos[1].pos.y, pos[2].pos.y));
	hi[0] = std::max(pos[0].pos.x, std::max(pos[1].pos.x, pos[2].pos.x));
	hi[1] = std::max(pos[0].pos.y, std::max(pos[1].pos.y, pos[2].pos.y));
}

/* A triangle and, half the time, its parallelogram's other half: a right
 * angle on the axes (any of its corners provoking, either diagonal), or
 * anything; its attributes the affine's, one of them sometimes off */
static void rnd_pair(VertexPosition *pos, VertexAttribute *attr, int32_t *lo, int32_t *hi,
	VertexPosition *lpos, VertexAttribute *lattr, int32_t *llo, int32_t *lhi)
{
	affine a;
	int i;
	rnd_affine(&a);
	if (rnd_n(4))
	{
		const int32_t x0 = (int32_t)rnd_n(1 << 12), y0 = (int32_t)rnd_n(1 << 12);
		const int32_t w = (int32_t)(1 + rnd_n(256)) * (rnd_n(2) ? 1 : -1);
		const int32_t h = (int32_t)(1 + rnd_n(256)) * (rnd_n(2) ? 1 : -1);
		const int corner = (int)rnd_n(3);
		const int32_t xs[3] = { x0, x0 + w, x0 }, ys[3] = { y0, y0, y0 + h };
		/* the other half: the corner opposite, the diagonal shared */
		/* (or a right triangle of another size, sharing some corners) */
		const int32_t ow = rnd_n(4) ? w : w + (int32_t)rnd_n(3) - 1, oh = rnd_n(4) ? h : h + (int32_t)rnd_n(3) - 1;
		const int32_t oxs[3] = { x0 + ow, x0, x0 + ow }, oys[3] = { y0 + oh, y0 + oh, y0 };
		const int ocorner = (int)rnd_n(3);
		affine oa = a;
		/* (or the other half flat in another Z, Q, fog or colour) */
		switch (rnd_n(8))
		{
		case 0: oa.z ^= 1u << rnd_n(32); break;
		case 1: oa.q = rnd_float(); break;
		case 2: oa.fog = rnd_float(); break;
		case 3: oa.rgba ^= 1u << rnd_n(32); break;
		default: break;
		}
		for (i = 0; i < 3; i++)
			set_vertex(&pos[(i + corner) % 3], &attr[(i + corner) % 3], xs[i], ys[i], &a);
		if (rnd_n(4))
			for (i = 0; i < 3; i++)
				set_vertex(&lpos[(i + ocorner) % 3], &lattr[(i + ocorner) % 3], oxs[i], oys[i], &oa);
		else
			for (i = 0; i < 3; i++)
				set_vertex(&lpos[i], &lattr[i], (int32_t)rnd_n(1 << 12), (int32_t)rnd_n(1 << 12), &a);
	}
	else
		for (i = 0; i < 3; i++)
		{
			set_vertex(&pos[i], &attr[i], (int32_t)rnd_n(1 << 16) - (1 << 15), (int32_t)rnd_n(1 << 16) - (1 << 15), &a);
			set_vertex(&lpos[i], &lattr[i], (int32_t)rnd_n(1 << 16) - (1 << 15), (int32_t)rnd_n(1 << 16) - (1 << 15), &a);
		}
	/* one attribute off, sometimes, on either triangle */
	if (rnd_n(3) == 0)
	{
		VertexPosition *const p = rnd_n(2) ? pos : lpos;
		VertexAttribute *const at = p == pos ? attr : lattr;
		const int k = (int)rnd_n(3);
		switch (rnd_n(7))
		{
		case 0: p[k].z ^= 1u << rnd_n(32); break;
		case 1: at[k].q = rnd_float(); break;
		case 2: at[k].fog = rnd_float(); break;
		case 3: at[k].rgba ^= 1u << rnd_n(32); break;
		case 4: at[k].uv.x ^= (uint16_t)(1u << rnd_n(16)); break;
		case 5: at[k].st.x = rnd_float(); break;
		default: at[k].st.y += 1.0f; break;
		}
	}
	bbox(pos, lo, hi);
	bbox(lpos, llo, lhi);
}

/* Whether compute_page_rect's block walk has a count that wrapped past
 * zero (its max block below its min, in the page's spill region) */
static bool page_rect_walk_wraps(uint32_t base_256, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t psm)
{
	const LocalDataStructure l = get_data_structure(psm);
	uint32_t pw, ph;
	if (!w || !h)
		return false;
	x -= (x >> l.page_width_log2) << l.page_width_log2;
	y -= (y >> l.page_height_log2) << l.page_height_log2;
	w += x;
	h += y;
	pw = ((w - 1) >> l.page_width_log2) + 1;
	ph = ((h - 1) >> l.page_height_log2) + 1;
	if (base_256 % 32 == 0 && !(pw == 1 && ph == 1))
		return false;
	return ((w - 1) >> l.block_width_log2) % 32 < (x >> l.block_width_log2) ||
	       ((h - 1) >> l.block_height_log2) % 32 < (y >> l.block_height_log2);
}

static uint64_t rnd_prim(void)
{
	uint64_t p = rnd64();
	if (rnd_n(2))
		p &= ~(uint64_t)(1u << 7); /* AA1 off */
	return p;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i;
	uint32_t psm, base, bx, by, nx, ny;
	unsigned candidates = 0, pairs = 0, feedback = 0, wrapped = 0, by_corner[3] = { 0, 0, 0 };

	for (psm = 0; psm < 64; psm++)
		CHECK(ParallelGS::pgs_psm_word_write_mask(psm) == RefPGS::psm_word_write_mask(psm), "write mask psm %u", psm);

	/* (PGS_UTIL_EQUIV_QUICK: without this sweep, which only the header's
	 * block mask needs, for runs that change nothing else) */
	if (!getenv("PGS_UTIL_EQUIV_QUICK"))
	/* every rect of blocks from every base and corner in a page, and
	 * counts past 8 (the C walks at most 8 per axis: only a block's low
	 * three bits place it) */
	for (psm = 0; psm < 64; psm++)
		for (base = 0; base < 32; base++)
			for (by = 0; by < 8; by++)
				for (bx = 0; bx < 8; bx++)
					for (ny = 1; ny <= (by ? 9u : 40u); ny++)
						for (nx = 1; nx <= (bx ? 9u : 40u); nx++)
							CHECK(ParallelGS::swizzle_block_mask_PS2(base, bx, by, nx, ny, psm) ==
									RefPGS::swizzle_block_mask_PS2(base, bx, by, nx, ny, psm),
								"block mask psm %u base %u (%u,%u) %ux%u", psm, base, bx, by, nx, ny);

	for (i = 0; i < n; i++)
	{
		/* page rects */
		{
			const uint32_t base_256 = rnd_n(1 << 14), x = rnd_n(2048), y = rnd_n(2048);
			const uint32_t w = rnd_n(8) ? rnd_n(1024) : 0, h = rnd_n(8) ? rnd_n(1024) : 0;
			const uint32_t rl = rnd_n(64), p = rnd_psm();
			const ParallelGS::pgs_page_rect c = ParallelGS::pgs_compute_page_rect(base_256, x, y, w, h, rl, p);
			if (page_rect_walk_wraps(base_256, x, y, w, h, p))
				/* (the old walk is some four billion blocks here: the
				 * block mask's counts past 8 above stand for it) */
				wrapped++;
			else
			{
				const RefPGS::PageRect r = RefPGS::compute_page_rect(base_256, x, y, w, h, rl, p);
				CHECK(memcmp(&c, &r, sizeof(c)) == 0, "page rect %u %u %u %u %u %u %u", base_256, x, y, w, h, rl, p);
			}
		}
		/* extents */
		{
			const uint32_t extent = rnd_n(2) ? 1u << rnd_n(11) : rnd_n(2048), wrap = rnd_n(4);
			const uint32_t lo = rnd_n(2) ? rnd_n(1024) : (1u << rnd_n(10)) - 1u;
			const uint32_t hi = rnd_n(2) ? rnd_n(1024) : (rnd_n(4) ? 1u << rnd_n(11) : 0u);
			const uint32_t levels = 1 + rnd_n(7);
			const ParallelGS::pgs_extent1d c = ParallelGS::pgs_compute_effective_texture_extent(extent, wrap, lo, hi, levels);
			const RefPGS::Extent1D r = RefPGS::compute_effective_texture_extent(extent, wrap, lo, hi, levels);
			CHECK(c.base == r.base && c.extent == r.extent, "extent %u %u %u %u %u", extent, wrap, lo, hi, levels);
		}
		/* feedback */
		{
			const uint64_t tex0 = rnd64(), clamp = rnd64();
			uint64_t frame = rnd64(), zbuf = rnd64();
			const uint32_t pages = rnd_n(2) ? 512 : 1024;
			/* the buffers at, just past or just short of the texture's page */
			if (rnd_n(2))
			{
				const uint32_t tpage = (uint32_t)(tex0 & 0x3fff) / 32;
				const uint32_t fpage = (tpage + rnd_n(3) - 1) & 0x1ff;
				frame = (frame & ~(uint64_t)0x1ff) | fpage;
				zbuf = (zbuf & ~(uint64_t)0x1ff) | ((tpage + rnd_n(3) - 1) & 0x1ff);
			}
			const uint32_t phys = rnd_n(2) ? ~0u : rnd_n(1 << 14);
			int cc, cd;
			bool rc, rd;
			ParallelGS::pgs_compute_has_potential_feedback(tex0, clamp, frame, zbuf, pages, &cc, &cd, phys);
			RefPGS::compute_has_potential_feedback(from_bits<TEX0Bits>(tex0), from_bits<CLAMPBits>(clamp),
				from_bits<FRAMEBits>(frame), from_bits<ZBUFBits>(zbuf), pages, rc, rd, phys);
			CHECK((cc != 0) == rc && (cd != 0) == rd, "feedback %llx %llx %llx %llx", (unsigned long long)tex0,
				(unsigned long long)clamp, (unsigned long long)frame, (unsigned long long)zbuf);
			feedback += rc || rd;
		}
		/* parallelograms */
		{
			VertexPosition pos[3], lpos[3];
			VertexAttribute attr[3], lattr[3];
			int32_t lo[2], hi[2], llo[2], lhi[2];
			const uint64_t prim = rnd_prim();
			ParallelGS::pgs_prim_order co, lco;
			RefPGS::PrimOrder ro, lro;
			bool rcand, rlcand;
			int ccand, clcand;
			rnd_pair(pos, attr, lo, hi, lpos, lattr, llo, lhi);
			memset(&co, 0, sizeof(co)); memset(&ro, 0, sizeof(ro));
			memset(&lco, 0, sizeof(lco)); memset(&lro, 0, sizeof(lro));
			ccand = ParallelGS::pgs_triangle_is_parallelogram_candidate(pos, attr, lo, hi, prim, &co);
			rcand = RefPGS::triangle_is_parallelogram_candidate(pos, attr, lo, hi, from_bits<PRIMBits>(prim), ro);
			CHECK((ccand != 0) == rcand && memcmp(&co, &ro, sizeof(co)) == 0, "candidate prim %llx", (unsigned long long)prim);
			clcand = ParallelGS::pgs_triangle_is_parallelogram_candidate(lpos, lattr, llo, lhi, prim, &lco);
			rlcand = RefPGS::triangle_is_parallelogram_candidate(lpos, lattr, llo, lhi, from_bits<PRIMBits>(prim), lro);
			CHECK((clcand != 0) == rlcand && memcmp(&lco, &lro, sizeof(lco)) == 0, "last candidate");
			candidates += rcand;
			if (rcand)
				by_corner[ro.x]++;
			if (rcand && rlcand)
			{
				const int cp = ParallelGS::pgs_triangles_form_parallelogram(lpos, lattr, &lco, pos, attr, &co, prim);
				const bool rp = RefPGS::triangles_form_parallelogram(lpos, lattr, lro, pos, attr, ro, from_bits<PRIMBits>(prim));
				CHECK((cp != 0) == rp, "parallelogram prim %llx", (unsigned long long)prim);
				pairs += rp;
			}
		}
	}
	printf("%s: pgs_util, %u checks (%u candidates, right-angled at A/B/C %u/%u/%u, %u parallelograms, %u with "
	       "feedback, %u page rects with a wrapped block walk), %u differ\n",
		s_fails ? "FAIL" : "PASS", s_checks, candidates, by_corner[0], by_corner[1], by_corner[2], pairs, feedback,
		wrapped, s_fails);
	/* every corner provokes: a right angle at B is a candidate too */
	if (!by_corner[0] || !by_corner[1] || !by_corner[2])
	{
		printf("FAIL: a corner never provokes\n");
		return 1;
	}
	return s_fails != 0;
}
