/* pgs_rr5_backdrop.c against the split of Ridge Racer V's widened backdrop
 * it replaces in GSInterface::drawing_kick_append
 * (pgs_rr5_backdrop_reference.hpp, from git), on random backdrop
 * triangles at every widened column count the core offers (and PAL's
 * six-wide layout): narrow and wide, inside the screen and past its edges,
 * with varied Q, depth and colour, and vertices exactly on column edges. The triangles kicked, in order, must
 * match byte for byte. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "pgs_rr5_backdrop_reference.hpp"
#include "pgs_rr5_backdrop.h"

static uint64_t s_rng = 0xbb67ae8584caa73bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static float rnd_f(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777216.0f; }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 300000;
	static const float columns[] = { 8.0f, 7.2f, 10.5f, 16.0f, 6.5f };
	unsigned fails = 0, kicked = 0, tiles = 0;

	for (unsigned i = 0; i < n; i++)
	{
		ParallelGS::VertexPosition pos[3];
		ParallelGS::VertexAttribute attr[3];
		memset(pos, 0, sizeof(pos));
		memset(attr, 0, sizeof(attr));
		const int32_t cx = (int32_t)rnd_n(14000) - 1000, cy = (int32_t)rnd_n(8000);
		const int32_t size = rnd_n(4) ? (int32_t)rnd_n(3000) : (int32_t)rnd_n(14000);
		for (unsigned v = 0; v < 3; v++)
		{
			pos[v].pos.x = cx + (int32_t)rnd_n(2 * size + 1) - size;
			pos[v].pos.y = cy + (int32_t)rnd_n(2 * size + 1) - size;
			pos[v].z = rnd_n(2) ? rnd() : rnd_n(1u << 24);
			attr[v].q = rnd_n(4) ? 1.0f : rnd_f(0.01f, 4.0f);
			attr[v].st.x = rnd_f(-2.0f, 2.0f);
			attr[v].st.y = rnd_f(-2.0f, 2.0f);
			attr[v].rgba = rnd();
			attr[v].fog = rnd_f(0.0f, 255.0f);
			attr[v].uv.x = (uint16_t)rnd(); attr[v].uv.y = (uint16_t)rnd();
		}
		if (rnd_n(8) == 0)
			pos[2] = pos[1]; /* degenerate */
		/* vertices on the game's column edges: in the PAL layout, at whole
		 * phases where the edge's column times the count is a multiple of six */
		static const int32_t edges[] = { -119, 2411, 4570, 6435, 8062, 9494, 10764 };
		if (rnd_n(4) == 0)
			for (unsigned v = 0; v < 3; v++)
				if (rnd_n(2))
					pos[v].pos.x = edges[rnd_n(7)];

		RefRR5Backdrop::g_columns = columns[rnd_n(5)];
		RefRR5Backdrop::g_pal = rnd_n(4) == 0;
		std::vector<RefRR5Backdrop::Kicked> ref;
		RefRR5Backdrop::split(pos, attr, ref);

		std::vector<RefRR5Backdrop::Kicked> got;
		pgs_rr5_backdrop bd;
		pgs_rr5_backdrop_prepare(pos, attr, RefRR5Backdrop::g_columns, RefRR5Backdrop::g_pal, &bd);
		for (int tile = bd.first_tile; tile < bd.columns && tile <= bd.max_phase; tile++)
		{
			ParallelGS::VertexPosition pp[PGS_RR5_BACKDROP_TILE_TRIANGLES * 3];
			ParallelGS::VertexAttribute pa[PGS_RR5_BACKDROP_TILE_TRIANGLES * 3];
			const unsigned t = pgs_rr5_backdrop_tile(&bd, tile, pp, pa);
			tiles++;
			for (unsigned k = 0; k < t; k++)
			{
				RefRR5Backdrop::Kicked kk;
				memcpy(kk.pos, pp + 3 * k, sizeof(kk.pos));
				memcpy(kk.attr, pa + 3 * k, sizeof(kk.attr));
				got.push_back(kk);
			}
		}

		kicked += (unsigned)ref.size();
		bool bad = ref.size() != got.size();
		for (size_t k = 0; !bad && k < ref.size(); k++)
			bad = memcmp(&ref[k], &got[k], sizeof(ref[k])) != 0;
		if (bad && fails++ < 5)
			printf("FAIL %u: columns %.1f pal %d: %zu triangles / %zu\n", i, RefRR5Backdrop::g_columns,
			       RefRR5Backdrop::g_pal, ref.size(), got.size());
	}
	printf("%s: pgs_rr5_backdrop, %u triangles (%u tiles, %u kicked), %u differ\n", fails ? "FAIL" : "PASS", n,
	       tiles, kicked, fails);
	return fails ? 1 : 0;
}
