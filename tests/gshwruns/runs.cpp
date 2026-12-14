// SPDX-License-Identifier: LGPL-3.0+
// RenderRuns' run loop, cut from GSRendererHW.cpp (RUNS_LOOP names the
// cut), as a function of a few fields: what the device is asked to draw,
// run by run, is what main.cpp compares between two cuts.
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSVertex.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"
#include "runs.h"

namespace RUNS_NS {
struct fake_device
{
	runs_sink* sink;
	void RenderHW(gs_hw_draw_config& c) { runs_sink_draw(sink, &c); }
};
static fake_device s_dev;
static fake_device* g_gs_device = &s_dev;

struct state
{
	gs_hw_draw_config m_conf, m_runs_conf;
	u32* m_af_seg_start;
	u32 m_af_seg_count, m_runs_n_gs, m_runs_index_cap;
	u16* m_runs_index;
	runs_sink* sink;
	void RefreshRunsCopy(u32 vmin, u32 vmax) { runs_sink_refresh(sink, vmin, vmax); }
	void loop(u32 ipp, u32 prims, bool expand, u32 vpp, bool each)
	{
		bool rebase;
		u32 r, p0, p1, k, vmin, vmax;
		rebase = !expand;
		if (m_runs_index_cap < m_conf.nindices)
			rebase = false;
#include RUNS_LOOP
	}
};
}

extern "C" void RUNS_FN(runs_case* c, runs_sink* sink)
{
	static RUNS_NS::state s;
	memcpy(&s.m_conf, &c->conf, sizeof(s.m_conf));
	s.m_af_seg_start   = c->seg_start;
	s.m_af_seg_count   = c->seg_count;
	s.m_runs_n_gs      = c->n_gs;
	s.m_runs_index_cap = c->index_cap;
	s.m_runs_index     = c->index_scratch;
	s.sink             = sink;
	RUNS_NS::s_dev.sink = sink;
	s.loop(c->ipp, c->prims, c->expand, c->vpp, c->each);
	memcpy(&sink->final_conf, &s.m_conf, sizeof(s.m_conf));
}
