/* pgs_texture_uv_page_rect and pgs_state_is_z_sensitive (pgs_util.c)
 * against GSInterface::texture_page_rects_read_uv and state_is_z_sensitive
 * they replace (pgs_tex_reads_reference.hpp, from git): random TEX0 words
 * over every PSM and stride, bases page aligned and not, UV boxes inside
 * and before the texture; random TEST and ZBUF words with every ZTE,
 * ZTST, ATE, ATST, AFAIL and ZMSK. The rect read (or the whole texture)
 * and the answer must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_tex_reads_reference.hpp"
#include "pgs_util.h"

static uint64_t s_rng = 0x9e3779b97f4a7c15ull ^ 0x7e5;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	static const uint32_t psms[] = { 0x00, 0x01, 0x02, 0x0a, 0x13, 0x14, 0x1b, 0x24, 0x2c, 0x30, 0x31, 0x32, 0x3a };
	unsigned fails = 0;
	for (unsigned i = 0; i < n; i++)
	{
		RefTexReads::Iface f;
		memset(&f, 0, sizeof(f));
		f.tracker.self = &f;
		f.registers.prim.bits = rnd64();
		const uint32_t c = f.registers.prim.desc.CTXT;
		f.ctx[c].tex0.bits = rnd64();
		if (rnd64() & 1)
			f.ctx[c].tex0.desc.PSM = psms[rnd64() % 13];
		if (rnd64() % 8 == 0)
			f.ctx[c].tex0.desc.TBW = (uint32_t)(rnd64() % 2);
		f.base = (uint32_t)(rnd64() % 16384) & ((rnd64() & 1) ? ~31u : ~0u);
		ivec4 uv;
		uv.x = (int32_t)(rnd64() % 2048) - (rnd64() % 10 == 0 ? 3000 : 0);
		uv.y = (int32_t)(rnd64() % 2048) - (rnd64() % 10 == 0 ? 3000 : 0);
		uv.z = (uv.x < 0 ? 0 : uv.x) + (int32_t)(rnd64() % 1024);
		uv.w = (uv.y < 0 ? 0 : uv.y) + (int32_t)(rnd64() % 1024);
		f.texture_page_rects_read_uv(uv);
		pgs_page_rect r;
		memset(&r, 0, sizeof(r));
		const int got = pgs_texture_uv_page_rect(f.base, f.ctx[c].tex0.bits, &uv, &r);
		if ((got != (f.read_full ? 0 : 1) || (got && memcmp(&r, &f.read, sizeof(r)))) && fails++ < 10)
			printf("FAIL %u: tex0 %016llx base %u uv %d,%d %d,%d\n", i, (unsigned long long)f.ctx[c].tex0.bits, f.base,
			       uv.x, uv.y, uv.z, uv.w);

		f.ctx[c].test.bits = rnd64();
		f.ctx[c].zbuf.bits = rnd64();
		const bool want = f.state_is_z_sensitive();
		if (want != (pgs_state_is_z_sensitive(f.ctx[c].test.bits, f.ctx[c].zbuf.bits) != 0) && fails++ < 10)
			printf("FAIL %u: test %016llx zbuf %016llx\n", i, (unsigned long long)f.ctx[c].test.bits,
			       (unsigned long long)f.ctx[c].zbuf.bits);
	}
	printf("%s: pgs_texture_uv_page_rect and pgs_state_is_z_sensitive, %u cases, %u differ\n", fails ? "FAIL" : "PASS",
	       n, fails);
	return fails != 0;
}
