/* SPDX-License-Identifier: LGPL-3.0+ */
/* The shuffle tests as GSRendererHW had them before GSHWShuffle.c
 * (reference.cpp, kept as they were), on a stand-in renderer with
 * gs_renderer_hw's layout: the state's C++ face, then the hardware
 * renderer's own data, as the real one is. */
#pragma once

#include "GS/GSState.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"

/* The texture cache's surfaces, as the tests take them */
class GSTextureCache
{
public:
	using Target = gs_tc_target;
	using Source = gs_tc_source;
};

class GSRendererHW : public GSState, public gs_hw_state
{
public:
	using TextureShuffleType = GSHWTextureShuffleType;
	using TextureShuffleChannels = GSHWTextureShuffleChannels;
	using TextureShuffleInfo = GSHWTextureShuffleInfo;

	gs_renderer_hw* AsC() { return reinterpret_cast<gs_renderer_hw*>(static_cast<gs_state*>(this)); }

	bool IsSinglePageDraw() const;
	bool NextDrawColClip() const;
	bool IsPossibleChannelShuffle() const;
	bool IsChannelShuffleIdentity(bool position) const;
	bool IsPageCopy() const;
	bool NextDrawMatchesShuffle() const;
	bool IsSplitTextureShuffle(GSTextureCache::Target* rt);
	GSVector4i GetSplitTextureShuffleDrawRect() const;
	u32 GetEffectiveTextureShuffleFbmsk() const;
	static GSVector4i GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages);
	static u32 Convert32BitTo16BitMask(u32 m);
	template <u32 primclass, bool fst>
	TextureShuffleInfo DetectTextureShuffleImpl();
	void DetectTextureShuffle();
	void DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex);
	bool ChannelShuffleCovered() const;
	static GSVector4i JoinedRect(const GSVector4i& a, const GSVector4i& b);
	bool DrawWithinPage(u32 psm) const;
	bool MagnifiesTexture() const;
	bool ShuffleKeepsLayout() const;
};

/* The stand-in over the C renderer's storage (it is never constructed:
 * the state's constructor makes a whole GS) */
static inline GSRendererHW* ref_of(gs_renderer_hw* r)
{
	return static_cast<GSRendererHW*>(reinterpret_cast<GSState*>(&r->gs));
}
