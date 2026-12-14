/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the run loop is given, and what it hands the device (runs.cpp) */
#ifndef GSHWRUNS_H
#define GSHWRUNS_H
#include "GS/Renderers/Common/GSHWDrawConfig.h"

#define RUNS_MAX_DRAWS 128
#define RUNS_MAX_IDX 768

typedef struct runs_case
{
	gs_hw_draw_config conf;
	u32 seg_start[64];
	u32 seg_count, n_gs, index_cap;
	u16* index_scratch;
	u32 ipp, prims, vpp;
	bool expand, each;
} runs_case;

/* One draw, as the device saw it: the config with its index pointer
 * read through (the indices it names, not where they sit) */
typedef struct runs_draw
{
	gs_hw_draw_config conf;
	u16 idx[RUNS_MAX_IDX];
	u32 refresh_vmin, refresh_vmax, refreshed;
} runs_draw;

typedef struct runs_sink
{
	runs_draw draws[RUNS_MAX_DRAWS];
	u32 count;
	u32 refresh_vmin, refresh_vmax, refreshed;
	u64 rng; /* the device's scribbles over the config it is handed */
	gs_hw_draw_config final_conf;
} runs_sink;

#ifdef __cplusplus
extern "C" {
#endif
void runs_sink_draw(runs_sink* s, gs_hw_draw_config* c);
void runs_sink_refresh(runs_sink* s, u32 vmin, u32 vmax);
void runs_old(runs_case* c, runs_sink* s);
void runs_new(runs_case* c, runs_sink* s);
#ifdef __cplusplus
}
#endif
#endif
