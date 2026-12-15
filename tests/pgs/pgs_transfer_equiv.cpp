/* pgs_transfer_upload_qwords, pgs_transfer_readback_bytes and
 * pgs_copy_cache_hazard (pgs_util.c) against the code of GSInterface's
 * init_transfer and flush_pending_transfer they replace
 * (pgs_transfer_reference.hpp, from git). Sizes: random TRXREG and
 * BITBLTBUF words (pad bits set too) over every pixel format and local
 * memories of 4 and 8 MiB, readbacks of exactly local memory among them. Hazards: long random sequences of uploads,
 * whole pages or not, into the cached page or another, in runs short and
 * past the 400 limit, from a fresh count every 20000; the counts, the first-reached flag and the
 * force-wait flag must match at every step. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_transfer_reference.hpp"
#include "pgs_util.h"

using namespace RefTransfer;

static uint64_t s_rng = 0x1f83d9abfb41bd6bull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, seen = 0, forced = 0;
	static const uint32_t psms[] = { 0x00, 0x01, 0x02, 0x0a, 0x13, 0x14, 0x1b, 0x24, 0x2c, 0x30, 0x31, 0x32, 0x3a, 0x3f };
	State o = {};
	uint32_t cur = 0, max = 0;

	for (unsigned i = 0; i < n; i++)
	{
		if (i % 20000 == 0)
		{
			/* a new game: no run of the limit seen yet */
			o = State();
			cur = max = 0;
		}
		o.vram_size = rnd_n(2) ? 4u << 20 : 8u << 20;
		o.transfer_state.copy.trxreg.bits = rnd64();
		o.transfer_state.copy.bitbltbuf.bits = rnd64();
		if (rnd_n(2))
		{
			o.transfer_state.copy.bitbltbuf.desc.DPSM = psms[rnd_n(14)];
			o.transfer_state.copy.bitbltbuf.desc.SPSM = psms[rnd_n(14)];
		}
		if (rnd_n(16) == 0)
		{
			/* exactly local memory (2048x2048 of 8 or 16 bits), or one row
			 * more */
			o.transfer_state.copy.trxreg.desc.RRW = 2048;
			o.transfer_state.copy.trxreg.desc.RRH = 2048 + rnd_n(2);
			o.transfer_state.copy.bitbltbuf.desc.SPSM = o.vram_size == (4u << 20) ? 0x13 : 0x02;
		}
		bool bad = o.upload_qwords() != pgs_transfer_upload_qwords(o.transfer_state.copy.trxreg.bits,
		                                                           o.transfer_state.copy.bitbltbuf.bits) ||
		           o.readback_bytes() != pgs_transfer_readback_bytes(o.transfer_state.copy.trxreg.bits,
		                                                             o.transfer_state.copy.bitbltbuf.bits, o.vram_size);

		/* an upload: mostly whole pages into the cached page, in long runs */
		PageRect r;
		const bool odd = rnd_n(600) == 0;
		r.page_width = odd ? 1 + rnd_n(2) : 1;
		r.page_height = odd ? 1 + rnd_n(2) : 1;
		o.transfer_state.copy.host_data_size_required = 1024;
		o.transfer_state.copy.host_data_size = rnd_n(800) ? 1024 : 512;
		o.transfer_state.copy.host_data_size_offset = rnd_n(800) ? 0 : 256;
		o.state_tracker.last_cpu_compatible_cache_TBP0 = 32;
		o.transfer_state.copy.bitbltbuf.desc.DBP = rnd_n(500) ? 32 : 64;
		if ((i / 100000) % 2)
			o.transfer_state.copy.bitbltbuf.desc.DBP = rnd_n(3) ? 32 : 64; /* short runs */

		bool ref_seen, ref_force;
		o.hazard(r, ref_seen, ref_force);
		const int candidate = r.page_width == 1 && r.page_height == 1 && o.transfer_state.copy.host_data_size_offset == 0 &&
		                      o.transfer_state.copy.host_data_size == o.transfer_state.copy.host_data_size_required;
		const uint32_t flags = pgs_copy_cache_hazard(candidate, o.transfer_state.copy.bitbltbuf.desc.DBP == 32, &cur, &max);
		/* the force flag only matters for whole-page uploads */
		const bool force = candidate && (flags & PGS_COPY_CACHE_HAZARD_FORCE_WAIT) != 0;
		seen += ref_seen;
		forced += ref_force;
		if (ref_seen != ((flags & PGS_COPY_CACHE_HAZARD_SEEN) != 0) || ref_force != force ||
		    cur != o.state_tracker.current_copy_cache_hazard_counter || max != o.state_tracker.max_copy_cache_hazard_counter)
			bad = true;
		if (bad && fails++ < 5)
			printf("FAIL %u: cur %u/%u max %u/%u\n", i, o.state_tracker.current_copy_cache_hazard_counter, cur,
			       o.state_tracker.max_copy_cache_hazard_counter, max);
	}
	printf("%s: pgs_transfer, %u transfers (limit first reached %u times, %u waits forced), %u differ\n",
	       fails ? "FAIL" : "PASS", n, seen, forced, fails);
	return fails ? 1 : 0;
}
