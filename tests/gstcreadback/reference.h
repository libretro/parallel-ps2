/* SPDX-License-Identifier: LGPL-3.0+ */
/* What readbacks (reference.cpp) reach: targets and sources as the
 * cache's C part lays them out seen from C++, local memory and the
 * device, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSOptionEnums.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSTexture.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"

#include <libretro.h>
extern "C" retro_log_printf_t log_cb;

extern GSDevice* g_ref_device;
extern gs_local_memory* g_ref_mem;
extern int g_ref_hpo;
extern bool g_ref_partial;
/* (the C local memory as the C++ code takes it: it reaches only the C part) */
static inline GSLocalMemory& RefMem() { return *reinterpret_cast<GSLocalMemory*>(g_ref_mem); }

struct RefTarget : gs_tc_target
{
	int id;
};
struct RefSource : gs_tc_source
{
};
u32 read_channels(u32 write_mask);

struct RefTC
{
	FastList<RefTarget*> m_dst[2];
	GSDownloadTexture* m_color_download_texture = nullptr;
	GSDownloadTexture* m_uint16_download_texture = nullptr;
	GSDownloadTexture* m_uint32_download_texture = nullptr;
	static constexpr u32 READ_BATCH_MAX = 8;
	GSDownloadTexture* m_read_batch_download[READ_BATCH_MAX] = {};
	int m_page_read_draw[4][GS_MAX_PAGES];
	u32 m_restored_pages[GS_MAX_PAGES / 32];

	struct PendingRead
	{
		GSDownloadTexture* dl;
		GIFRegTEX0 TEX0;
		GSVector4i tr;
		GSVector4i drc;
		u32 write_mask;
		int last_draw;
	};
	struct ReadBatch
	{
		PendingRead pending[READ_BATCH_MAX];
		RefTarget* target[READ_BATCH_MAX];
		GSVector4i drawn_before[READ_BATCH_MAX];
		u32 count;
		u32 shared_used;
	};
	bool PrepareDownloadTexture(u32 width, u32 height, GSTexture::Format format, GSDownloadTexture** tex, u32 extent_w = 0, u32 extent_h = 0);
	bool ReadQueue(RefTarget* t, const GSVector4i& r, GSDownloadTexture** own, u32* shared_used, PendingRead* out, u32 channels = 0xf);
	bool ReadStore(const PendingRead& p);
	bool Read(RefTarget* t, const GSVector4i& r);
	void Read(RefSource* t, const GSVector4i& r);
	bool ReadBatchQueue(ReadBatch* b, RefTarget* t, const GSVector4i& r, u32 channels = 0xf);
	void ReadBatchStore(ReadBatch* b);
	void ClearPageReadDraws();
	void StampPageReadDraws(const GIFRegTEX0& TEX0, const GSVector4i& r, int draw, u32 channels);
	void MemRestored(const u32* changed);
	void TargetsRestored();
	bool TakeRestoredPages(u32 bp, u32 bw, u32 psm, const GSVector4i& r);
};
