/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWVR.c replaces (VRColorDrawn, VRColorAge,
 * VRDepthDrawn, GetVRDepth, vr_z_scale), as GSRendererHW.cpp had them at
 * 3721543ec, kept as they were: the bodies made free functions of the C
 * state, their members its fields; the depth target lookup the C one the
 * texture cache's FindDepthTarget is, the device its inline wrappers over
 * the C device (driver.c's stand-ins). */
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/Common/GSDevice.h"

/* (the device's snapshot, named before the state's is) */
static gs_texture* ref_device_vr_snapshot() { return g_gs_device_c->m_vr_snapshot; }

typedef gs_hw_vr_pair VRDepthPair;
typedef gs_hw_vr_frame_buffer VRFrameBuffer;
#define VR_DEPTH_PAIRS GS_HW_VR_DEPTH_PAIRS
#define VR_FRAME_BUFFERS GS_HW_VR_FRAME_BUFFERS
#define m_vr_frame_buffers (r->hw.m_vr_frame_buffers)
#define m_vr_pairs (r->hw.m_vr_pairs)
#define m_vr_snapshot (r->hw.m_vr_snapshot)
#define m_vr_snapshot_scale (r->hw.m_vr_snapshot_scale)
#define m_vr_age (r->hw.m_vr_age)
#define m_vr_frame (r->hw.m_vr_frame)
#define m_vr_output_tex (r->hw.m_vr_output_tex)
#define m_vr_output_bp (r->hw.m_vr_output_bp)
#define m_vr_output_scale (r->hw.m_vr_output_scale)

static gs_tc_target* ref_find_depth_target(u32 zbp)
{
	return gs_tc_find_depth_target(g_tc->lists[1], zbp);
}

static float vr_z_scale(u32 zpsm)
{
	switch (GSLocalMemory::m_psm[zpsm].trbpp)
	{
		case 16: return 1.0f / 65536.0f;
		case 24: return 1.0f / 16777216.0f;
		default: break;
	}
	return 1.0f / 4294967296.0f;
}

extern "C" void ref_vr_color_drawn(gs_renderer_hw* r, u32 fbp)
{
	VRFrameBuffer* slot = &m_vr_frame_buffers[0];
	int i;
	for (i = 0; i < VR_FRAME_BUFFERS; i++)
	{
		VRFrameBuffer* f = &m_vr_frame_buffers[i];
		if (f->age && f->fbp == fbp)
		{
			slot = f;
			break;
		}
		if (f->age < slot->age)
			slot = f;
	}
	slot->fbp = fbp;
	slot->age = ++m_vr_age;
}

extern "C" u32 ref_vr_color_age(gs_renderer_hw* r, u32 fbp)
{
	int i;
	for (i = 0; i < VR_FRAME_BUFFERS; i++)
	{
		if (m_vr_frame_buffers[i].age && m_vr_frame_buffers[i].fbp == fbp)
			return m_vr_frame_buffers[i].age;
	}
	return 0;
}

extern "C" void ref_vr_depth_drawn(gs_renderer_hw* r, u32 fbp, u32 zbp, u32 zpsm)
{
	VRDepthPair* pair   = NULL;
	VRDepthPair* oldest = &m_vr_pairs[0];
	int i;
	for (i = 0; i < VR_DEPTH_PAIRS; i++)
	{
		VRDepthPair* p = &m_vr_pairs[i];
		if (p->valid && p->zbp == zbp)
		{
			pair = p;
			break;
		}
		if (!p->valid || (oldest->valid && p->age < oldest->age))
			oldest = p;
	}

	m_vr_age++;

	/* The first draw of a frame, or the first for another frame buffer,
	 * is about to clear or overwrite a complete drawing: keep it. A game
	 * at thirty frames a second shows the last frame for another vsync
	 * while it draws the next, from the clear on. */
	if (pair && (pair->fbp != fbp || pair->frame != m_vr_frame))
	{
		gs_tc_target* ds = ref_find_depth_target(zbp);
		if (ds && g_gs_device->VRSnapshotDepth(static_cast<GSTexture*>(ds->m_texture)))
		{
			m_vr_snapshot       = *pair;
			m_vr_snapshot.age   = m_vr_age;
			m_vr_snapshot_scale = ds->m_scale;
		}
	}
	if (!pair)
		pair = oldest;

	pair->fbp   = fbp;
	pair->zbp   = zbp;
	pair->zpsm  = zpsm;
	pair->age   = m_vr_age;
	pair->frame = m_vr_frame;
	pair->valid = true;
}

extern "C" bool ref_get_vr_depth(gs_renderer_hw* r, GSTexture* color, GSTexture** depth, bool* encoded, float* z_scale)
{
	const VRDepthPair* pair   = NULL;
	const VRDepthPair* latest = NULL;
	gs_tc_target* ds;
	bool have_snapshot, picture_older, live;
	float scale;
	u32 fbp;
	int i, c;

	/* One call a vsync: what is drawn from here is the next frame's. */
	m_vr_frame++;

	c = (color == m_vr_output_tex[1]) ? 1 : (color == m_vr_output_tex[0]) ? 0 : -1;
	if (c < 0 || !color)
		return false;

	fbp   = m_vr_output_bp[c];
	scale = m_vr_output_scale[c];

	/* The depth buffer the frame buffer was last drawn with; failing
	 * that, the one drawn with last of all. A frame buffer no depth was
	 * drawn with is most often the scene copied there to be shown,
	 * through a blur, a filter or a trail pass, and its depth is that of
	 * the scene, in its own buffer, at the same place. */
	for (i = 0; i < VR_DEPTH_PAIRS; i++)
	{
		const VRDepthPair* p = &m_vr_pairs[i];
		if (!p->valid)
			continue;
		if (p->fbp == fbp)
			pair = p;
		if (!latest || p->age > latest->age)
			latest = p;
	}
	if (!pair)
		pair = latest;
	if (!pair)
		return false;

	/* The snapshot is the drawing the buffer held before it was begun
	 * again. Where the picture shown was last drawn before that, the
	 * picture is of the frame the snapshot is of; where after, of the
	 * frame the buffer holds now. */
	have_snapshot = m_vr_snapshot.valid && m_vr_snapshot.zbp == pair->zbp &&
	                m_vr_snapshot_scale == scale && ref_device_vr_snapshot();
	picture_older = have_snapshot && ref_vr_color_age(r, fbp) < m_vr_snapshot.age;

	ds   = ref_find_depth_target(pair->zbp);
	live = ds && ds->m_scale == scale && ds->m_texture &&
	       static_cast<GSTexture*>(ds->m_texture)->GetState() == GSTexture::State::Dirty;

	if (live && !picture_older)
	{
		*depth   = static_cast<GSTexture*>(ds->m_texture);
		*encoded = false;
		*z_scale = vr_z_scale(pair->zpsm);
		return true;
	}
	if (have_snapshot)
	{
		*depth   = static_cast<GSTexture*>(ref_device_vr_snapshot());
		*encoded = true;
		*z_scale = vr_z_scale(m_vr_snapshot.zpsm);
		return true;
	}
	return false;
}
