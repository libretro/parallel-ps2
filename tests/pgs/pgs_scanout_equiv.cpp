/* pgs_scanout.c against the GSRenderer code it replaces
 * (pgs_scanout_reference.hpp, from git): the head of vsync on random
 * SMODE1/SMODE2/SYNCV/EXTWRITE words (every CMOD and the LCs told apart,
 * VDP 480 and 483 among them), sampling grids, scanout factors, option
 * sets and promoted images of too few or enough layers; compute_circuit_rect
 * on random DISPLAY words, phases and promoted sizes; and the blur
 * heuristic on random render passes. The mode, raster, offsets, factors,
 * flags, debug labels, promoted images kept, sampling rectangles and blur
 * verdicts must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_scanout_reference.hpp"
#include "pgs_scanout.h"

using namespace RefScanout;

static uint64_t s_rng = 0xcbbb9d5dc1059ed8ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

template <typename T> static void set_bits(T &reg, uint64_t bits)
{
	memset(&reg, 0, sizeof(reg));
	memcpy(&reg, &bits, sizeof(reg) < sizeof(bits) ? sizeof(reg) : sizeof(bits));
}

static const char *kind_labels[] = {
	nullptr, "DTV 720x480 progressive", "NTSC, field %u", "NTSC, field %u|Progressive scan", "PAL, field %u",
	"HDTV 1080i, field %u", "HDTV 720p", "VGA 640x480", "Weird undocumented 640x480",
};

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, known = 0, hi_res = 0, blurs = 0;
	static const uint32_t lcs[] = { 32, 22, 15, 29, 0, 7 };
	static const uint32_t cmods[] = { 0, 2, 3, 1 };
	GSRenderer o;

	for (unsigned i = 0; i < n; i++)
	{
		PrivRegisterState priv;
		set_bits(priv.smode1, rnd64());
		set_bits(priv.smode2, rnd64());
		set_bits(priv.syncv, rnd64());
		set_bits(priv.extwrite, rnd_n(8) ? 0 : rnd64());
		priv.smode1.CMOD = cmods[rnd_n(4)];
		priv.smode1.LC = rnd_n(8) ? lcs[rnd_n(6)] : rnd_n(128);
		if (rnd_n(3) == 0)
			priv.syncv.VDP = rnd_n(2) ? 480 : 483;

		VSyncInfo info = {};
		info.phase = rnd_n(2);
		info.force_progressive = rnd_n(2);
		info.overscan = rnd_n(2);
		info.anti_blur = rnd_n(2);
		info.high_resolution_scanout = rnd_n(4);
		info.high_res_scanout_full_field = rnd_n(2);
		info.high_res_scanout_filtered = rnd_n(2);
		const uint32_t sx = rnd_n(4), sy = rnd_n(4);

		Vulkan::Image img1, img2;
		img1.width = img2.width = 640;
		img1.height = img2.height = 448;
		img1.info.layers = 1u << rnd_n(7);
		img2.info.layers = 1u << rnd_n(7);
		const Vulkan::Image *p1 = rnd_n(2) ? &img1 : nullptr, *p2 = rnd_n(2) ? &img2 : nullptr;

		const Head h = o.head(priv, info, sx, sy, p1, p2);

		pgs_scanout_request req;
		req.cmod = priv.smode1.CMOD;
		req.lc = priv.smode1.LC;
		req.interlaced = priv.smode2.INT;
		req.ffmd = priv.smode2.FFMD;
		req.vdp = priv.syncv.VDP;
		req.extwrite = priv.extwrite.WRITE;
		req.sampling_x_log2 = sx;
		req.sampling_y_log2 = sy;
		req.high_resolution = info.high_resolution_scanout;
		req.force_progressive = info.force_progressive;
		req.overscan = info.overscan;
		req.full_field = info.high_res_scanout_full_field;
		req.filtered = info.high_res_scanout_filtered;
		pgs_scanout_plan plan;
		pgs_scanout_setup(&req, &plan);

		bool bad = h.unknown != (plan.kind == PGS_SCANOUT_UNKNOWN);
		if (!h.unknown && !bad)
		{
			known++;
			hi_res += h.high_resolution_scanout != 0;
			std::string labels, want = kind_labels[plan.kind];
			for (size_t l = 0; l < h.labels.size(); l++)
				labels += (l ? "|" : "") + h.labels[l];
			const Vulkan::Image *n1 = p1 && p1->get_create_info().layers >= plan.promoted_layers ? p1 : nullptr;
			const Vulkan::Image *n2 = p2 && p2->get_create_info().layers >= plan.promoted_layers ? p2 : nullptr;
			bad = labels != want || h.high_resolution_scanout != plan.high_resolution ||
			      h.scanout_scale_x_log2 != plan.scale_x_log2 || h.scanout_scale_y_log2 != plan.scale_y_log2 ||
			      h.super_samples != plan.super_samples || h.is_interlaced != (plan.interlaced != 0) ||
			      h.force_deinterlace != (plan.force_deinterlace != 0) ||
			      h.alternative_sampling != (plan.alternative_sampling != 0) ||
			      h.double_strike != (plan.double_strike != 0) || h.field_aware_rendering != (plan.field_aware != 0) ||
			      h.scanout_filtered != (plan.filtered != 0) || h.clock_divider != plan.mode.divider ||
			      h.mode_width != plan.mode.width || h.mode_height != plan.mode.height ||
			      h.scan_offset_x != plan.mode.offset_x || h.scan_offset_y != plan.mode.offset_y ||
			      h.promoted1 != n1 || h.promoted2 != n2;
		}

		/* a circuit's rectangle */
		DISPLAYBits display;
		set_bits(display, rnd64());
		Vulkan::Image promoted;
		promoted.width = 1 + rnd_n(1024);
		promoted.height = 1 + rnd_n(1024);
		promoted.info.layers = 1;
		const bool use_promoted = rnd_n(4) == 0;
		const uint32_t phase = rnd_n(2);
		const GSRenderer::SamplingRect r = GSRenderer::compute_circuit_rect(priv, phase, display, info.force_progressive,
		                                                                    use_promoted ? &promoted : nullptr);
		pgs_sampling_rect nr;
		uint64_t display_bits;
		memcpy(&display_bits, &display, sizeof(display_bits));
		pgs_circuit_rect(priv.smode2.INT, priv.smode2.FFMD, info.force_progressive, phase, display_bits,
		                 use_promoted ? promoted.width : 0, use_promoted ? promoted.height : 0, &nr);
		if (r.valid_extent.width != nr.valid_width || r.valid_extent.height != nr.valid_height ||
		    r.image_extent.width != nr.image_width || r.image_extent.height != nr.image_height ||
		    r.phase_offset != nr.phase_offset || r.phase_stride != nr.phase_stride)
			bad = true;

		/* the blur heuristic */
		static PrimitiveAttribute prims[80];
		static VertexPosition pos[240];
		static VertexAttribute attr[240];
		RenderPass rp;
		rp.num_primitives = rnd_n(8) ? rnd_n(12) : rnd_n(80);
		const int32_t dx = (int32_t)rnd_n(64), dy = (int32_t)rnd_n(64);
		for (uint32_t p = 0; p < rp.num_primitives; p++)
		{
			memset(&prims[p], 0, sizeof(prims[p]));
			prims[p].state = (uint32_t)rnd64() & ~(7u << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET);
			prims[p].state |= rnd_n(3) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
			if (rnd_n(8))
				prims[p].state &= ~(1u << STATE_BIT_PERSPECTIVE);
			prims[p].tex = (uint32_t)rnd64() & ~(uint32_t)TEX_PER_SAMPLE_BIT & ~0xffffu;
			prims[p].tex |= rnd_n(2) | (rnd_n(6) ? TEX_PER_SAMPLE_BIT : 0);
			for (uint32_t v = 0; v < 3; v++)
			{
				memset(&pos[3 * p + v], 0, sizeof(pos[0]));
				memset(&attr[3 * p + v], 0, sizeof(attr[0]));
				pos[3 * p + v].pos.x = (int32_t)rnd_n(1000);
				pos[3 * p + v].pos.y = (int32_t)rnd_n(1000);
				const bool shifted = rnd_n(6) == 0;
				attr[3 * p + v].uv.x = (uint16_t)(pos[3 * p + v].pos.x + dx + (shifted ? (int32_t)rnd_n(3) : 0));
				attr[3 * p + v].uv.y = (uint16_t)(pos[3 * p + v].pos.y + dy + (shifted ? (int32_t)rnd_n(3) : 0));
			}
		}
		o.buffers.prim = prims;
		o.buffers.pos = pos;
		o.buffers.attr = attr;
		for (uint32_t inst = 0; inst < 3; inst++)
		{
			const bool ref = o.render_pass_instance_is_deduced_blur(rp, inst);
			blurs += ref;
			if (ref != (pgs_instance_is_deduced_blur(prims, pos, attr, rp.num_primitives, inst) != 0))
				bad = true;
		}

		if (bad && fails++ < 5)
			printf("FAIL %u: CMOD %u LC %u INT %u FFMD %u kind %d\n", i, unsigned(priv.smode1.CMOD),
			       unsigned(priv.smode1.LC), unsigned(priv.smode2.INT), unsigned(priv.smode2.FFMD), plan.kind);
	}
	printf("%s: pgs_scanout, %u vsyncs (%u on a known mode, %u beyond native, %u blurs), %u differ\n",
	       fails ? "FAIL" : "PASS", n, known, hi_res, blurs, fails);
	return fails ? 1 : 0;
}
