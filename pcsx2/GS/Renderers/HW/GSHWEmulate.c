/* See GSHWEmulate.h. C89. */
#include "GSHWEmulate.h"
#include "../../GSPsm.h"
#include "../../gs_rect.h"
#include "../../gs_vector.h"
#include "../Common/GSDeviceBase.h"

#define CC(r) ((r)->hw.m_cached_ctx)

void gs_hw_emulate_zbuffer(gs_renderer_hw* r, const gs_tc_target* ds)
{
	gs_hw_draw_config* c = &r->hw.m_conf;
	/* (the most the Z format holds: depth past it is clamped, after
	 * rasterising, on the GS) */
	const u32 max_z = 0xFFFFFFFFu >> (gs_psm[CC(r).ZBUF.PSM].fmt * 8);
	const gs_rectf* mx = (const gs_rectf*)&r->gs.m_vt.m_max.p;
	u32* md = (u32*)&c->cb_vs.max_depth;
	float* ta = (float*)&c->cb_ps.TA_MaxDepth_Af;
	float f[4];
	int z[4];
	bool clamp_z;

	if (ds && CC(r).TEST.ZTE)
	{
		c->depth.ztst = CC(r).TEST.ZTST;
		/* AA1 lines: coverage below 0x80, Z never written */
		c->depth.zwe = (CC(r).ZBUF.ZMSK || (r->gs.PRIM->AA1 && r->gs.m_vt.m_primclass == GS_LINE_CLASS)) ? 0 : 1;
	}
	else
		c->depth.ztst = ZTST_ALWAYS;

	/* (Z alone, truncated as the CPU's vector conversion does) */
	f[0] = f[1] = f[3] = 0.0f;
	f[2] = mx->z;
	gs_v4i_storeu(z, gs_v4i_cvtt_i32(gs_v4i_loadu(f)));
	clamp_z = (u32)z[2] > max_z;

	md[0] = md[1] = 0xFFFFFFFFu;
	/* No clamp: the most depth there is, so a shader writing depth clamped
	 * or not (Vulkan's dynamic one) writes it as it was */
	ta[2] = 1.0f;
	c->ps.zclamp = 0;

	if (clamp_z)
	{
		if (r->gs.m_vt.m_primclass == GS_SPRITE_CLASS || r->gs.m_vt.m_primclass == GS_POINT_CLASS)
			md[0] = md[1] = max_z;
		else if (!CC(r).ZBUF.ZMSK)
		{
			/* (depth as the device takes it: 2^-32 with clip control,
			 * else 2^-24) */
			ta[2] = (float)max_z * (g_gs_device_c->m_features.clip_control ? (float)(1.0 / 4294967296.0) : (float)(1.0 / 16777216.0));
			c->ps.zclamp = 1;
		}
	}
}

/* PS_ATST's */
#define PS_ATST_NONE 0u
#define PS_ATST_LEQUAL 1u
#define PS_ATST_GEQUAL 2u
#define PS_ATST_EQUAL 3u
#define PS_ATST_NOTEQUAL 4u

void gs_hw_emulate_atst(const gs_renderer_hw* r, float* aref, u32* atst, bool pass_2)
{
	static const u32 inverted[] = {ATST_ALWAYS, ATST_NEVER, ATST_GEQUAL, ATST_GREATER, ATST_NOTEQUAL, ATST_LESS, ATST_LEQUAL, ATST_EQUAL};
	const u32 t = pass_2 ? inverted[CC(r).TEST.ATST] : CC(r).TEST.ATST;
	const float a = (float)CC(r).TEST.AREF;

	if (!CC(r).TEST.ATE)
		return;

	switch (t)
	{
		case ATST_LESS:
			*aref = a - 0.1f;
			*atst = PS_ATST_LEQUAL;
			break;
		case ATST_LEQUAL:
			*aref = a - 0.1f + 1.0f;
			*atst = PS_ATST_LEQUAL;
			break;
		case ATST_GEQUAL:
			*aref = a - 0.1f;
			*atst = PS_ATST_GEQUAL;
			break;
		case ATST_GREATER:
			*aref = a - 0.1f + 1.0f;
			*atst = PS_ATST_GEQUAL;
			break;
		case ATST_EQUAL:
			*aref = a;
			*atst = PS_ATST_EQUAL;
			break;
		case ATST_NOTEQUAL:
			*aref = a;
			*atst = PS_ATST_NOTEQUAL;
			break;
		default:
			/* (never: no draw; always: no test) */
			*atst = PS_ATST_NONE;
			break;
	}
}
