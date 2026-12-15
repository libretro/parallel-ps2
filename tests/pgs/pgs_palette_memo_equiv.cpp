/* pgs_palette_memo (pgs_palette_memo.c) against the palette memoization
 * in GSInterface::handle_clut_upload it replaces
 * (pgs_palette_memo_reference.hpp, from git): random runs of CLUT uploads
 * drawn from a few registers so they repeat, writing 16-colour,
 * 256-colour, both-bank and every-entry masks, a palette cache that
 * sometimes gives the latest instance back (a replacing upload), and
 * resets. The instance each upload ends on, whether it was found, the
 * texture-state dirtying and the memo's entries in order must match. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pgs_palette_memo_reference.hpp"
#include "pgs_palette_memo.h"

static uint64_t s_rng = 0x853c49e6748fea9bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)atoi(argv[1]) : 2000;
	unsigned differ = 0, uploads = 0, hits = 0, replacing = 0;

	for (unsigned run = 0; run < runs && differ < 5; run++)
	{
		RefMemo::Interface o;
		pgs_palette_memo memo;
		pgs_palette_memo_reset(&memo);
		uint32_t clut = 0, latest = 0, next_instance = 1;
		unsigned new_dirty = 0;
		uint32_t cache_answer = 0;
		o.update_palette_cache = [&](const RefMemo::PaletteUploadDescriptor &) { return cache_answer; };

		/* a few uploads, repeated */
		RefMemo::PaletteUploadDescriptor pool[12];
		const unsigned pool_size = 2 + rnd_n(11);
		for (unsigned k = 0; k < pool_size; k++)
		{
			memset(&pool[k], 0, sizeof(pool[k]));
			pool[k].tex0.bits = (uint64_t)rnd() << 32 | rnd_n(4);
			pool[k].texclut.bits = rnd_n(3);
			pool[k].csm2_x_bias = rnd_n(2);
			pool[k].csm2_x_offsets[rnd_n(4)] = rnd_n(2);
			pool[k].csm1_mask = rnd_n(2);
			pool[k].csm1_reference_base = rnd_n(2);
		}

		const unsigned steps = 50 + rnd_n(600);
		for (unsigned s = 0; s < steps; s++)
		{
			if (rnd_n(40) == 0)
			{
				o.render_pass.num_memoized_palettes = 0;
				pgs_palette_memo_reset(&memo);
				continue;
			}
			RefMemo::PaletteUploadDescriptor desc = pool[rnd_n(pool_size)];
			uint32_t mask;
			switch (rnd_n(5))
			{
			case 0: mask = 1u << rnd_n(16); break;
			case 1: mask = 0xffffu << rnd_n(16); break;
			case 2: mask = (1u << rnd_n(16)) * 0x10001u; break;
			case 3: mask = UINT32_MAX; break;
			default: mask = (0xffffu << rnd_n(16)) | ((0xffffu << rnd_n(16)) << 16); break;
			}
			/* (handle_clut_upload sets the incoming instance first) */
			desc.incoming_clut_instance = o.render_pass.clut_instance;
			cache_answer = rnd_n(5) == 0 ? o.render_pass.latest_clut_instance : next_instance++;

			/* the old memo */
			RefMemo::PageRectCLUT page = { mask };
			bool old_replacing = false;
			const bool old_miss = o.memoize(desc, page, old_replacing);

			/* the C, as handle_clut_upload drives it now */
			pgs_palette_upload up;
			memcpy(&up, &desc, sizeof(up));
			up.incoming_clut_instance = clut;
			const uint32_t found = pgs_palette_memo_find(&memo, &up, mask);
			bool new_miss = found == UINT32_MAX;
			bool new_replacing = false;
			if (!new_miss)
			{
				if (found != clut)
					new_dirty++;
				clut = found;
			}
			else
			{
				clut = cache_answer;
				new_replacing = latest == clut;
				latest = clut;
				new_dirty++;
				pgs_palette_memo_add(&memo, &up, mask, clut, new_replacing);
			}
			uploads++;
			hits += !new_miss;
			replacing += new_miss && new_replacing;

			/* the same outcome, and the same memo, oldest first */
			bool bad = old_miss != new_miss || old_replacing != new_replacing || clut != o.render_pass.clut_instance ||
			           latest != o.render_pass.latest_clut_instance || new_dirty != o.dirty_marks ||
			           memo.count != o.render_pass.num_memoized_palettes;
			unsigned i = 0;
			for (unsigned slot = memo.oldest; !bad && slot != 0xff; slot = memo.entries[slot].newer, i++)
			{
				const auto &a = o.render_pass.memoized_palettes[i];
				const pgs_palette_memo_entry &b = memo.entries[slot];
				if (a.clut_instance != b.clut_instance || a.csa_mask != b.csa_mask ||
				    memcmp(&a.upload, &b.upload, sizeof(b.upload)) != 0)
					bad = true;
			}
			if (bad)
			{
				if (differ++ < 5)
					printf("run %u step %u: miss %d/%d clut %u/%u count %u/%u\n", run, s, old_miss, new_miss,
					       o.render_pass.clut_instance, clut, o.render_pass.num_memoized_palettes, memo.count);
				break;
			}
		}
	}

	printf("%s: pgs_palette_memo, %u CLUT uploads (%u found memoized, %u replacing), %u differ\n",
	       differ ? "FAIL" : "PASS", uploads, hits, replacing, differ);
	return differ ? 1 : 0;
}
