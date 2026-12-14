/* Six small renderer helpers in pgs_util.c against the gs_renderer.cpp
 * functions they replace (pgs_renderer_helpers_reference.hpp):
 *   pgs_effective_z_psm, pgs_clut_upload_format: every pair of 6-bit
 *     formats;
 *   pgs_copy_is_fused_nibble, pgs_copy_pipeline_key: transfers with
 *     every source and destination format, every direction, offsets and
 *     sizes on and off the 8-pixel grid, the other bits random;
 *   pgs_align_coarse_tiles: every tile count to 4096 against every
 *     power of two to 64;
 *   pgs_instance_might_field_render: heights about the 256-row line at
 *     every tile size.
 * Every answer must match. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_renderer_helpers_reference.hpp"
#include "pgs_util.h"

using namespace pgs_renderer_helpers_reference;

static uint64_t s_rng = 0xBB67AE8584CAA73Bull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400000;
	unsigned fails = 0, checks = 0, fused = 0, i;
	uint32_t a, b;

	for (a = 0; a < 64; a++)
		for (b = 0; b < 64; b++)
		{
			checks += 2;
			if (deduce_effectice_z_psm(a, b) != pgs_effective_z_psm(a, b) && fails++ < 10)
				printf("FAIL z psm %x %x\n", a, b);
			if (upload_clut_format(a, b) != pgs_clut_upload_format(a, b) && fails++ < 10)
				printf("FAIL clut format %x %x\n", a, b);
		}

	for (i = 0; i < n; i++)
	{
		CopyDescriptor d;
		uint32_t k_old, k_new;
		bool f_old;
		int f_new;
		d.bitbltbuf.bits = rnd64();
		d.trxpos.bits = rnd64();
		d.trxreg.bits = rnd64();
		d.trxdir.bits = rnd64();
		if (rnd64() & 1)
			d.bitbltbuf.desc.DPSM = PSMT4;
		if (rnd64() & 1)
			d.bitbltbuf.desc.SPSM = (rnd64() & 1) ? PSMT4 : (rnd64() & 1) ? PSMT4HL : PSMT8;
		if (rnd64() & 1)
		{
			/* on the grid, sometimes one of the four off it */
			const uint64_t r = rnd64();
			d.trxpos.desc.DSAX = (uint32_t)(r & 0xff) * 8;
			d.trxpos.desc.DSAY = (uint32_t)((r >> 8) & 0xff) * 8;
			d.trxreg.desc.RRW = (uint32_t)((r >> 16) & 0xff) * 8;
			d.trxreg.desc.RRH = (uint32_t)((r >> 24) & 0xff) * 8;
			switch ((r >> 32) & 7)
			{
			case 0: d.trxpos.desc.DSAX |= 1u << ((r >> 36) % 3); break;
			case 1: d.trxpos.desc.DSAY |= 1u << ((r >> 36) % 3); break;
			case 2: d.trxreg.desc.RRW |= 1u << ((r >> 36) % 3); break;
			case 3: d.trxreg.desc.RRH |= 1u << ((r >> 36) % 3); break;
			default: break;
			}
		}
		f_old = copy_is_fused_nibble(d);
		f_new = pgs_copy_is_fused_nibble(d.bitbltbuf.bits, d.trxpos.bits, d.trxreg.bits, d.trxdir.bits);
		k_old = copy_pipeline_key(d);
		k_new = pgs_copy_pipeline_key(d.bitbltbuf.bits, d.trxpos.bits, d.trxreg.bits, d.trxdir.bits);
		fused += f_old;
		checks += 2;
		if ((f_old != (f_new != 0) || k_old != k_new) && fails++ < 10)
			printf("FAIL copy %u: fused %d/%d key %x/%x\n", i, (int)f_old, f_new, k_old, k_new);
	}

	for (a = 0; a <= 4096; a++)
		for (b = 1; b <= 64; b <<= 1)
		{
			checks++;
			if (align_coarse_tiles(a, b) != pgs_align_coarse_tiles(a, b) && fails++ < 10)
				printf("FAIL align %u %u\n", a, b);
		}

	for (i = 0; i < n; i++)
	{
		RenderPass rp;
		const uint64_t r = rnd64();
		rp.coarse_tile_size_log2 = 3 + (uint32_t)(r % 7);
		rp.instances[0].base_y = (uint32_t)((r >> 8) % 300);
		rp.instances[0].coarse_tiles_height = (uint32_t)((r >> 20) % 40);
		checks++;
		if (render_pass_instance_might_field_render(rp, 0) !=
		        (pgs_instance_might_field_render(rp.instances[0].base_y, rp.instances[0].coarse_tiles_height,
		                                         rp.coarse_tile_size_log2) != 0) &&
		    fails++ < 10)
			printf("FAIL field %u\n", i);
	}

	printf("%s: pgs renderer helpers, %u checks (%u fused-nibble copies), %u differ\n", fails ? "FAIL" : "PASS", checks,
	       fused, fails);
	return fails != 0;
}
