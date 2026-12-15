/* pgs_clut_descriptors and the CLUT batches (pgs_clut.c), driven as
 * GSRenderer::flush_palette_upload now drives them, against the function
 * as it was (pgs_clut_batch_reference.hpp, from git), on random runs of
 * palette uploads: 4- and 8-bit palettes, 16- and 32-bit colours, CSM1
 * and CSM2, banks 0 and others, read in order or out of it, wrapping
 * past the last CLUT instance. The descriptors written, and every push,
 * dispatch, barrier and hazard label in order, must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_clut_batch_reference.hpp"
#include "pgs_clut.h"

using namespace RefClutBatch;

static uint64_t s_rng = 0x5be0cd19137e2179ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 200000;
	unsigned fails = 0, batches = 0;
	static const uint32_t psms[] = { PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMCT32 };
	static const uint32_t cpsms[] = { PSMCT32, PSMCT16, PSMCT16S, PSMCT24 };
	for (unsigned it = 0; it < n; it++)
	{
		GSRenderer o;
		o.direct_cmd->log = &o.log;
		o.base_clut_instance = rnd_n(4) ? rnd_n(1024) : 1020 + rnd_n(4);
		o.next_clut_instance = rnd_n(1024);
		const uint32_t count = 1 + rnd_n(rnd_n(4) ? 8 : 40);
		uint32_t expected = o.base_clut_instance;
		for (uint32_t i = 0; i < count; i++)
		{
			PaletteUploadDescriptor u;
			memset(static_cast<void *>(&u), 0, sizeof(u));
			u.tex0.bits = rnd64();
			u.tex0.desc.PSM = psms[rnd_n(6)];
			u.tex0.desc.CPSM = cpsms[rnd_n(4)];
			if (rnd_n(2))
				u.tex0.desc.CSA = 0;
			u.texclut.bits = rnd64();
			u.csm2_x_bias = (uint32_t)rnd64();
			for (int k = 0; k < 4; k++)
				u.csm2_x_offsets[k] = (uint32_t)rnd64();
			u.csm1_reference_base = (uint32_t)rnd64();
			u.csm1_mask = (uint32_t)rnd64();
			/* mostly the instance just before, sometimes another */
			u.incoming_clut_instance = rnd_n(5) ? expected : rnd_n(1024);
			if (u.incoming_clut_instance == (o.base_clut_instance + 1 + i) % CLUTInstances)
				u.incoming_clut_instance = expected;
			expected = (o.base_clut_instance + 1 + i) % CLUTInstances;
			o.palette_uploads.push_back(u);
		}
		std::vector<PaletteUploadDescriptor> uploads_copy = o.palette_uploads;
		const uint32_t base = o.base_clut_instance;
		o.flush();
		const std::vector<std::string> ref_events = o.log.events;
		const std::vector<CLUTDescriptor> ref_descs = o.log.descs;

		/* as flush_palette_upload does now */
		Log log;
		const pgs_palette_upload *uploads = reinterpret_cast<const pgs_palette_upload *>(uploads_copy.data());
		const uint32_t first = (base + 1) % CLUTInstances;
		pgs_clut_descriptors(uploads, count, first, CLUTInstances, log.allocate(count));
		pgs_clut_batch_cursor cursor;
		pgs_clut_batch batch;
		pgs_clut_batches_begin(&cursor, uploads, first, CLUTInstances);
		while (pgs_clut_next_batch(&cursor, uploads, count, first, CLUTInstances, &batch))
		{
			if (batch.hazard)
				log.add("Hazard - incoming %u", batch.read_index);
			log.add("push %u %u %u", batch.count, batch.read_index, batch.wg_offset);
			log.add("dispatch");
			if (batch.barrier_after)
				log.add("barrier");
			batches++;
		}

		bool bad = log.events != ref_events || log.descs.size() != ref_descs.size() ||
		           memcmp(log.descs.data(), ref_descs.data(), ref_descs.size() * sizeof(CLUTDescriptor));
		if (bad && fails++ < 3)
		{
			printf("FAIL %u: %zu events / %zu\n", it, ref_events.size(), log.events.size());
			for (size_t k = 0; k < ref_events.size() || k < log.events.size(); k++)
				printf("  %-34s | %s\n", k < ref_events.size() ? ref_events[k].c_str() : "",
				       k < log.events.size() ? log.events[k].c_str() : "");
		}
	}
	printf("%s: pgs_clut_batch, %u flushes (%u dispatches), %u differ\n", fails ? "FAIL" : "PASS", n, batches, fails);
	return fails ? 1 : 0;
}
