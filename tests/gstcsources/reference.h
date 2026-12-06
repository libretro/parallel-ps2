/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the source lookups and lifetime (reference.cpp) reach: targets and
 * sources as the cache's C part lays them out seen from C++, the cache's
 * lists and source map, and the rest of the cache as the test's own: each
 * call into it logged as the C's stubs log theirs. */
#pragma once

#include <cstring>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemoryMaps.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCDrop.h"
#include "GS/Renderers/HW/GSTCPaletteMap.h"
#include "GS/Renderers/Common/GSTextureBase.h"

extern bool g_ref_no_depth;
extern const u32* g_ref_clut;
extern const void* g_ref_gpu_clut;
extern u64 g_ref_source_memory;
void RefLog(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0);
bool RefFrameOrZ(u32 tbp);
long long RefTargetId(const gs_tc_target* t);
long long RefSourceId(const gs_tc_source* s);

struct RefTarget : gs_tc_target
{
	bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
	void Update() { RefLog(20, RefTargetId(this)); }
	bool ResizeTexture(int w, int h, bool recycle_old = true)
	{
		RefLog(21, RefTargetId(this), w, h, recycle_old);
		return true;
	}
	void UnscaleRTAlpha() { RefLog(22, RefTargetId(this)); }
};

struct RefSource : gs_tc_source
{
	static constexpr u32 ALIVE = GS_TC_SOURCE_ALIVE;
	void Init(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
	void Destroy();
	void Update(const GSVector4i& r, int layer = 0) { RefLog(23, RefSourceId(this), r.x * 100000ll + r.y, r.z * 100000ll + r.w, layer); }
	void SetPages() { RefLog(24, RefSourceId(this)); }
	bool ClutMatch(const u32* clut, u16 pal) { return gs_tc_source_clut_match(this, clut, pal); }
};

static inline u32 RefMemUsage(GS_TC_TEX* t)
{
	/* GSTexture::GetMemUsage */
	const gs_texture* const tex = reinterpret_cast<const gs_texture*>(t);
	return tex->m_size.x * tex->m_size.y * (tex->m_format == GSTextureFormatKind::UNorm8 ? 1 : 4);
}
void RefRecycle(GS_TC_TEX* t);

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct SourceMap
	{
		gs_tc_source_map* m;
		FastList<RefSource*>& Map(u32 page) { return FastList<RefSource*>::Of(&m->map[page]); }
		void Add(RefSource* s, const GIFRegTEX0& TEX0) { (void)TEX0; gs_tc_source_map_add(m, s); }
	};
	FastList<RefTarget*> m_dst[2];
	SourceMap m_src;
	RefSource* m_temporary_source = nullptr;

	static bool CanTranslate(u32 bp, u32 bw, u32 spsm, const GSVector4i& r, u32 dbp, u32 dpsm, u32 dbw)
	{
		return gs_tc_can_translate(bp, bw, spsm, r.v, dbp, dpsm, dbw);
	}
	static GSVector4i TranslateAlignedRectByPage(RefTarget* t, u32 sbp, u32 spsm, u32 sbw, const GSVector4i& src_r, bool is_invalidation = false)
	{
		GSVector4i r;
		gs_tc_translate_rect_by_page(r.v, t->m_TEX0.TBP0, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, sbp, spsm, sbw, src_r.v, is_invalidation);
		return r;
	}
	static bool FullRectDirty(RefTarget* target, u32 rgba_mask) { return gs_tc_full_rect_dirty_mask(target, rgba_mask); }
	bool CopyRGBFromDepthToColor(RefTarget* dst, RefTarget* depth_src)
	{
		RefLog(26, RefTargetId(dst), RefTargetId(depth_src));
		return true;
	}
	void AttachPaletteToSource(RefSource* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
	{
		RefLog(27, RefSourceId(s), pal, need_gs_texture, update_alpha_minmax);
	}
	RefSource* NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
	RefSource* LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
		const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp,
		bool req_color, bool req_alpha);

	RefSource* LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
		const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF,
		bool req_color = true, bool req_alpha = true, bool palette = false);
};
