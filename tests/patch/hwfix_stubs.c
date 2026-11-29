/* SPDX-License-Identifier: LGPL-3.0+ */
/* What GSHwHack.c reaches besides its name tables: the renderer, the
 * texture cache, the device and the GS tables. The database reader only
 * looks names up, so none of it is called; a call aborts. */
#include <stdlib.h>

#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/GSBackend.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"

EmuGSOptions GSConfig;
int gs_state_n;
gs_device* g_gs_device_c;
gs_psm_attr gs_psm[64];
u32 gs_util_shared_bits[64][2];

#define NOT_CALLED abort()

float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r) { (void)r; NOT_CALLED; return 0.0f; }
gs_point gs_renderer_hw_target_size(gs_renderer_hw* r) { gs_point p = {0, 0}; (void)r; NOT_CALLED; return p; }
gs_hw_draw_config* gs_renderer_hw_begin_hle_draw(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, float rt_scale,
	GS_TC_TEX* tex, float tex_scale, const int unscaled_rect[4])
{
	(void)r; (void)rt; (void)ds; (void)rt_scale; (void)tex; (void)tex_scale; (void)unscaled_rect;
	NOT_CALLED;
	return NULL;
}
void gs_renderer_hw_end_hle_draw(gs_renderer_hw* r, bool force) { (void)r; (void)force; NOT_CALLED; }
bool gs_renderer_hw_sw_prim_render(gs_renderer_hw* r, bool a, bool b) { (void)r; (void)a; (void)b; NOT_CALLED; return false; }
bool gs_renderer_hw_can_use_sw_sprite_render(gs_renderer_hw* r) { (void)r; NOT_CALLED; return false; }
void gs_renderer_hw_sw_sprite_render(gs_renderer_hw* r) { (void)r; NOT_CALLED; }
gs_tc_target* gs_tc_lookup_target(const GIFRegTEX0* TEX0, gs_point size, float scale, int type)
{
	(void)TEX0; (void)size; (void)scale; (void)type;
	NOT_CALLED;
	return NULL;
}
gs_tc_target* gs_tc_lookup_target_ex(const GIFRegTEX0* TEX0, gs_point size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int draw_rc[4])
{
	(void)TEX0; (void)size; (void)scale; (void)type; (void)used; (void)fbmask; (void)is_frame; (void)preload;
	(void)preserve_rgb; (void)preserve_alpha; (void)draw_rc;
	NOT_CALLED;
	return NULL;
}
gs_tc_target* gs_tc_create_target(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4])
{
	(void)TEX0; (void)size; (void)valid_size; (void)scale; (void)type; (void)used; (void)fbmask; (void)is_frame;
	(void)preload; (void)preserve_target; (void)draw_rc;
	NOT_CALLED;
	return NULL;
}
GS_TC_TEX* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need)
{
	(void)clut; (void)pal; (void)need;
	NOT_CALLED;
	return NULL;
}
void gs_tc_invalidate_video_mem_type(int type, u32 bp) { (void)type; (void)bp; NOT_CALLED; }
void gs_tc_invalidate_temporary_source(void) { NOT_CALLED; }
void gs_tc_target_scale_rt_alpha(gs_tc_target* t) { (void)t; NOT_CALLED; }
bool gs_tc_target_resize_texture(gs_tc_target* t, int w, int h) { (void)t; (void)w; (void)h; NOT_CALLED; return false; }
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale) { (void)t; (void)cannot_scale; NOT_CALLED; }
void gs_tc_target_update_drawn(gs_tc_target* t, const int r[4], bool can_resize) { (void)t; (void)r; (void)can_resize; NOT_CALLED; }
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize) { (void)t; (void)r; (void)can_resize; NOT_CALLED; }
void gs_clut_read32_gpu(gs_clut* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA) { (void)c; (void)TEX0; (void)TEXA; NOT_CALLED; }
gs_point gs_pcrtc_resolution(const gs_pcrtc* p) { gs_point r = {0, 0}; (void)p; NOT_CALLED; return r; }
bool gs_draw_try_alpha_test(const gs_draw_query* q, u32* fm, u32* zm) { (void)q; (void)fm; (void)zm; NOT_CALLED; return false; }
u32 gs_psm_end_block(u32 bp, u32 bw, u32 psm, int r, int b) { (void)bp; (void)bw; (void)psm; (void)r; (void)b; NOT_CALLED; return 0; }
