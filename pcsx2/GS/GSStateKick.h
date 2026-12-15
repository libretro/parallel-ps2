/* What GSState.c and GSStateKickMultiISA.c share. The vertex kick
 * handlers (the XYZ/XYZF2 register and packed writes, the vertex kick and
 * the auto-flush checks they make) are the GS's hottest path and are built
 * once per multi-ISA tier in GSStateKickMultiISA.c; the rest of the state
 * is built once in GSState.c. */

#ifndef GS_STATE_KICK_H
#define GS_STATE_KICK_H

#include "common/Pcsx2Defs.h"
#include "common/CpuFeatures.h"
#include "common/MathUtils.h"
#include "GSState.h"
#include "GSVertexKick.h"
#include "gs_cvt.h"

/* The format table (GSLocalMemoryMultiISA.c's). C++ already has it from
 * GSLocalMemory.h, as GSLocalMemoryPsm, whose base is the attributes: a
 * second declaration with the C type would conflict there. */
#ifdef __cplusplus
#define GSS_PSM(psm) (static_cast<gs_psm_attr*>(&gs_lm_psm_table[(psm)]))
#else
extern gs_lm_psm gs_lm_psm_table[64];
#define GSS_PSM(psm) (&gs_lm_psm_table[(psm)].attr)
#endif

/* Inlined at every call, so a handler's constant primitive, auto flush
 * and index order fold the way the templates they were did */
#if defined(_MSC_VER)
#define GSS_INLINE static __forceinline
#elif defined(__GNUC__)
#define GSS_INLINE static __inline__ __attribute__((always_inline))
#else
#define GSS_INLINE static
#endif

static INLINE bool gss_is_auto_flush_draw(const struct gs_state* s)
{
	const gs_draw_query q = gs_state_draw_query(s);
	return gs_draw_reads_own_target_for_memory(&q, GS_STATE_LM(s)->m_vm_bytes) != 0;
}

static INLINE u32 gss_num_indices_for_prim(u32 prim)
{
	switch (prim)
	{
		case GS_POINTLIST:
		case GS_INVALID:
			return 1;
		case GS_LINELIST:
		case GS_SPRITE:
		case GS_LINESTRIP:
			return 2;
		case GS_TRIANGLELIST:
		case GS_TRIANGLESTRIP:
		case GS_TRIANGLEFAN:
			return 3;
		default:
			return 0;
	}
}

static INLINE u32 gss_max_vertices_for_prim(u32 prim)
{
	switch (prim)
	{
		/* Four indices per 1 vertex. */
		case GS_POINTLIST:
		case GS_INVALID:

		/* Indices are shifted left by 2 to form quads. */
		case GS_LINELIST:
		case GS_LINESTRIP:
			return (0xFFFF / 4) - 4;

		/* Four indices per two vertices. */
		case GS_SPRITE:
			return (0xFFFF / 2) - 2;

		case GS_TRIANGLELIST:
		case GS_TRIANGLESTRIP:
		case GS_TRIANGLEFAN:
		default:
			return (0xFFFF - 3);
	}
}

/* A vertex's texel position in the texture, clamped to its edge */
static INLINE void gss_tex_coord(const struct gs_state* s, const union gs_vertex* v, bool round, int* x, int* y)
{
	if (s->PRIM->FST)
	{
		*x = v->f.U >> 4;
		*y = v->f.V >> 4;
	}
	else
	{
		const float sc = pcsx2_min_f((v->f.ST.S / v->f.RGBAQ.Q), 1.0f);
		const float tc = pcsx2_min_f((v->f.ST.T / v->f.RGBAQ.Q), 1.0f);
		const float fx = (1 << s->m_context->TEX0.TW) * sc;
		const float fy = (1 << s->m_context->TEX0.TH) * tc;

		*x = f32_to_s32_sat(round ? gs_roundf(fx) : fx);
		*y = f32_to_s32_sat(round ? gs_roundf(fy) : fy);
	}
}

/* A rect from one point; a line one wide made wider, rects being
 * exclusive of their ends */
static INLINE void gss_widen_thin(int r[4])
{
	if (r[0] == r[2])
		r[2] += 1;
	if (r[1] == r[3])
		r[3] += 1;
}

static INLINE bool gss_rects_meet(const int a[4], const int b[4])
{
	return !gs_v4i_rempty(gs_v4i_rintersect(gs_v4i_loadu(a), gs_v4i_loadu(b)));
}

/* A draw borrows this full-capacity view until its backend has consumed
 * the vertices. The decoder and state files retain native guest data. */
typedef struct gs_rr5_view
{
	GSDrawingEnvironment env;
	struct gs_vertex_trace trace;
	const GSDrawingEnvironment* guest_env;
	gs_drawing_context* guest_context;
	union gs_vertex* guest_vertices;
	u32 guest_tail;
	u32 guest_next;
	u16 *guest_indices;
	u16 backdrop_indices[672];
	u16 button_indices[1024];
	unsigned full_overlay;
	union gs_vertex vertices[GS_STATE_VERTEX_CAPACITY];
} gs_rr5_view;

#ifdef __cplusplus
extern "C" {
#endif

/* GSState.c's, for the handlers: out of line, off the common path */
void gss_check_flushes(struct gs_state* s);
void gss_compact_skipped_vertices(struct gs_state* s);
void gss_auto_flush_overlap(struct gs_state* s, bool pixel);

#ifdef __cplusplus
}
#endif

/* The handler set (GSStateKickMultiISA.c), per tier: points the state's
 * XYZ/XYZF2 handler tables at that tier's kicks. Chosen at reset. */
MULTI_ISA_PROTOS(void, gs_state_set_prim_handlers, (struct gs_state* s, bool index_swap));

#endif
