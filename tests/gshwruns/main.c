/* SPDX-License-Identifier: LGPL-3.0+ */
/* RenderRuns' run loop as it is (runs_new) against the one before
 * (runs_old, cut from the previous GSRendererHW.cpp): random draws split
 * into runs, by segment or one primitive each, with indices rebased or
 * not and shader-expanded or not; the device scribbles over the config
 * each run hands it, as a backend may. Every run must reach the device
 * the same: the config byte for byte with its indices read through, the
 * copy refresh before it, and the config left after the last. */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "runs.h"

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

void runs_sink_draw(runs_sink* s, gs_hw_draw_config* c)
{
	runs_draw* d;
	u32 n, i;
	if (s->count >= RUNS_MAX_DRAWS)
		return;
	d = &s->draws[s->count++];
	memcpy(&d->conf, c, sizeof(*c));
	d->conf.indices = NULL;
	memset(d->idx, 0, sizeof(d->idx));
	n = c->nindices < RUNS_MAX_IDX ? c->nindices : RUNS_MAX_IDX;
	if (c->indices)
		memcpy(d->idx, c->indices, n * sizeof(u16));
	d->refresh_vmin = s->refresh_vmin;
	d->refresh_vmax = s->refresh_vmax;
	d->refreshed    = s->refreshed;
	s->refreshed    = 0;
	/* a backend's writes: a few bytes of the config, not its pointers */
	for (i = 0; i < 4; i++)
	{
		u32 off;
		s->rng ^= s->rng << 13;
		s->rng ^= s->rng >> 7;
		s->rng ^= s->rng << 17;
		off = (u32)(s->rng >> 20) % (u32)sizeof(gs_hw_draw_config);
		if (off >= offsetof(gs_hw_draw_config, ps) && off < offsetof(gs_hw_draw_config, ps) + sizeof(c->ps))
			((u8*)c)[off] ^= (u8)(s->rng >> 8);
	}
}

void runs_sink_refresh(runs_sink* s, u32 vmin, u32 vmax)
{
	s->refresh_vmin = vmin;
	s->refresh_vmax = vmax;
	s->refreshed    = 1;
}

static u16 s_indices[RUNS_MAX_IDX];
static u16 s_scratch_old[RUNS_MAX_IDX], s_scratch_new[RUNS_MAX_IDX];
static runs_sink s_a, s_b;
static runs_case s_case;

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, draws = 0;

	for (seed = 1; seed <= n; seed++)
	{
		runs_case* c = &s_case;
		u32 nverts, ni, base;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		memset(c, 0, sizeof(*c));
		for (i = 0; i < sizeof(c->conf); i++)
			((u8*)&c->conf)[i] = (u8)rnd();
		c->ipp    = 1 + rnd_n(3);
		c->expand = rnd_n(4) == 0;
		c->vpp    = (rnd() & 1) ? 1 : 2;
		c->prims  = 1 + rnd_n(RUNS_MAX_IDX / 3 - 1);
		if (c->prims > 40 && (rnd() & 1))
			c->prims = 1 + rnd_n(40);
		ni        = c->prims * c->ipp;
		nverts    = c->expand ? c->prims * c->vpp : 1 + rnd_n(200);
		/* indices from 0 often, or from a later vertex, ascending or not */
		base = (rnd() & 1) ? 0 : rnd_n(nverts);
		for (i = 0; i < ni; i++)
			s_indices[i] = (u16)((rnd() & 1) ? (base + i / 2) % nverts : rnd_n(nverts));
		c->conf.indices          = s_indices;
		c->conf.nindices         = ni;
		c->conf.indices_per_prim = c->ipp;
		c->conf.nverts           = nverts;
		c->conf.verts            = (void*)(size_t)0x10000;
		c->each      = (rnd() & 1) != 0;
		c->n_gs      = 1 + rnd_n(3);
		c->seg_count = rnd_n(12);
		for (i = 0; i < c->seg_count; i++)
			c->seg_start[i] = (i ? c->seg_start[i - 1] : 0) + rnd_n(c->prims * c->n_gs / 4 + 2);
		c->index_cap = (rnd() & 3) ? RUNS_MAX_IDX : rnd_n(RUNS_MAX_IDX);

		memset(&s_a, 0, sizeof(s_a));
		memset(&s_b, 0, sizeof(s_b));
		s_a.rng = s_b.rng = 0x1234567ull ^ seed;
		c->index_scratch = s_scratch_old;
		runs_old(c, &s_a);
		c->index_scratch = s_scratch_new;
		runs_new(c, &s_b);

		draws += s_a.count;
		if (s_a.count != s_b.count
			|| memcmp(s_a.draws, s_b.draws, sizeof(runs_draw) * s_a.count) != 0
			|| memcmp(&s_a.final_conf, &s_b.final_conf, sizeof(s_a.final_conf)) != 0)
		{
			if (fails++ < 10)
				printf("FAIL seed %u: %u/%u draws\n", seed, s_a.count, s_b.count);
		}
	}
	printf("%s: gshwruns, %u batches, %u runs, %u differ\n", fails ? "FAIL" : "PASS", n, draws, fails);
	return fails != 0;
}
