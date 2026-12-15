/* The pipeline records and the handoff in C
 * (Granite/vulkan/pipeline_records.c).
 *
 * The records are what the pipeline list on disk holds: their size and
 * every field's offset must be what they were (records_reference.hpp, cut
 * from git). Threads record at once: every record kept exactly once, up
 * to the room, and the count capped there.
 *
 * The handoff: builder threads hand pipelines over through their own
 * queues while the recording thread collects, some builders handing over
 * more than they were dealt: every pipeline is collected once, in each
 * builder's order, or destroyed once when its queue was full, and none
 * is left after the close. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <vector>
#include <thread>
#include <atomic>
#include "records_reference.hpp"
#include "pipeline_records.h"

static unsigned s_fails;
#define CHECK(c, ...) do { if (!(c) && s_fails++ < 10) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static std::atomic<long> s_destroyed;
static VKAPI_ATTR void VKAPI_CALL fake_destroy(VkDevice, VkPipeline, const VkAllocationCallbacks *) { s_destroyed++; }

struct Collected
{
	std::vector<std::vector<uint64_t>> per_builder;
};
static void stage(void *program, uint64_t hash, granite_pipeline pipeline, void *user)
{
	Collected *c = static_cast<Collected *>(user);
	const unsigned builder = (unsigned)(uintptr_t)program;
	if (builder >= c->per_builder.size() || (uint64_t)(uintptr_t)pipeline.pipeline != hash + 1 ||
	    pipeline.dynamic_mask != (uint32_t)hash)
		s_fails++;
	else
		c->per_builder[builder].push_back(hash);
}

int main(void)
{
#define SAME(T1, T2, f) CHECK(offsetof(T1, f) == offsetof(T2, f), #T2 "." #f " moved")
	CHECK(sizeof(Old::RenderPassSignature) == sizeof(granite_render_pass_signature), "signature size");
	SAME(Old::RenderPassSignature, granite_render_pass_signature, formats);
	SAME(Old::RenderPassSignature, granite_render_pass_signature, samples);
	SAME(Old::RenderPassSignature, granite_render_pass_signature, num_color);
	CHECK(sizeof(Old::ComputePipelineRecord) == sizeof(granite_compute_pipeline_record), "compute record size");
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, program_hash);
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, pipeline_hash);
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, static_words);
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, spec_constants);
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, spec_masks);
	SAME(Old::ComputePipelineRecord, granite_compute_pipeline_record, subgroup_size_tag);
	CHECK(sizeof(Old::GraphicsPipelineRecord) == sizeof(granite_graphics_pipeline_record), "graphics record size");
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, program_hash);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, pipeline_hash);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, render_pass_hash);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, static_words);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, spec_constants);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, spec_masks);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, subgroup_size_tag);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, blend_constants);
	SAME(Old::GraphicsPipelineRecord, granite_graphics_pipeline_record, pass);
#undef SAME

	/* records: threads at once, past the room */
	for (unsigned run = 0; run < 20 && !s_fails; run++)
	{
		granite_pipeline_records *r = granite_pipeline_records_create();
		const unsigned nthreads = 2 + run % 4;
		const unsigned per = run < 10 ? 300 : 1500;
		std::vector<std::thread> ts;
		for (unsigned t = 0; t < nthreads; t++)
			ts.emplace_back([r, t, per]() {
				for (unsigned k = 0; k < per; k++)
				{
					granite_compute_pipeline_record c;
					memset(&c, 0, sizeof(c));
					c.pipeline_hash = ((uint64_t)t << 32) | k;
					c.program_hash = ~c.pipeline_hash;
					granite_pipeline_records_add_compute(r, &c);
					granite_graphics_pipeline_record g;
					memset(&g, 0, sizeof(g));
					g.pipeline_hash = ((uint64_t)t << 32) | k;
					g.render_pass_hash = ~g.pipeline_hash;
					granite_pipeline_records_add_graphics(r, &g);
				}
			});
		for (auto &th : ts)
			th.join();
		const granite_compute_pipeline_record *c;
		const granite_graphics_pipeline_record *g;
		const unsigned nc = granite_pipeline_records_compute(r, &c);
		const unsigned ng = granite_pipeline_records_graphics(r, &g);
		const unsigned total = nthreads * per;
		CHECK(nc == (total < GRANITE_COMPUTE_PIPELINE_RECORDS ? total : GRANITE_COMPUTE_PIPELINE_RECORDS),
		      "run %u: %u compute records of %u", run, nc, total);
		CHECK(ng == (total < GRANITE_GRAPHICS_PIPELINE_RECORDS ? total : GRANITE_GRAPHICS_PIPELINE_RECORDS),
		      "run %u: %u graphics records of %u", run, ng, total);
		std::vector<char> seen(nthreads * per);
		for (unsigned k = 0; k < nc; k++)
		{
			const unsigned t = (unsigned)(c[k].pipeline_hash >> 32), i = (unsigned)c[k].pipeline_hash;
			CHECK(t < nthreads && i < per && !seen[t * per + i] && c[k].program_hash == ~c[k].pipeline_hash,
			      "run %u: compute record %u torn or twice", run, k);
			if (t < nthreads && i < per)
				seen[t * per + i] = 1;
		}
		for (unsigned k = 0; k < ng; k++)
			CHECK(g[k].render_pass_hash == ~g[k].pipeline_hash, "run %u: graphics record %u torn", run, k);
		granite_pipeline_records_free(r);
	}
	{
		const granite_compute_pipeline_record *c = NULL;
		CHECK(granite_pipeline_records_compute(NULL, &c) == 0 && c == NULL, "no records");
	}

	/* the handoff */
	static VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkDestroyPipeline = fake_destroy;
	for (unsigned run = 0; run < 60 && !s_fails; run++)
	{
		const unsigned nbuilders = 1 + run % 5;
		std::vector<size_t> jobs(nbuilders);
		std::vector<unsigned> gives(nbuilders);
		for (unsigned b = 0; b < nbuilders; b++)
		{
			jobs[b] = (run * 7 + b * 13) % 400;
			/* some hand over more than they were dealt */
			gives[b] = (unsigned)jobs[b] + ((b + run) % 3 == 0 ? 50 : 0);
		}
		Collected col;
		col.per_builder.resize(nbuilders);
		granite_pipeline_handoff h = { NULL, 0 };
		s_destroyed = 0;
		CHECK(granite_pipeline_handoff_open(&h, nbuilders, jobs.data(), stage, &col), "run %u: open", run);
		std::atomic<unsigned> done(0);
		std::vector<std::thread> ts;
		for (unsigned b = 0; b < nbuilders; b++)
			ts.emplace_back([&, b]() {
				for (unsigned k = 0; k < gives[b]; k++)
				{
					const uint64_t hash = ((uint64_t)b << 32) | k;
					granite_pipeline p;
					p.pipeline = (VkPipeline)(uintptr_t)(hash + 1);
					p.dynamic_mask = (uint32_t)hash;
					granite_pipeline_handoff_give(&h, b, (void *)(uintptr_t)b, hash, p, VK_NULL_HANDLE, &table);
				}
				done++;
			});
		/* the recording thread collects while they build */
		while (done < nbuilders)
			granite_pipeline_handoff_collect(&h, stage, &col);
		for (auto &th : ts)
			th.join();
		granite_pipeline_handoff_close(&h, stage, &col);
		CHECK(h.queues == NULL && h.count == 0, "run %u: not closed", run);
		long collected = 0, given = 0;
		for (unsigned b = 0; b < nbuilders; b++)
		{
			given += gives[b];
			collected += (long)col.per_builder[b].size();
			for (size_t k = 1; k < col.per_builder[b].size(); k++)
				CHECK(col.per_builder[b][k] > col.per_builder[b][k - 1], "run %u: builder %u out of order", run, b);
			CHECK(col.per_builder[b].size() >= jobs[b] || col.per_builder[b].size() == gives[b],
			      "run %u: builder %u lost some of its dealt jobs (%zu of %zu)", run, b, col.per_builder[b].size(), jobs[b]);
		}
		CHECK(collected + s_destroyed == given, "run %u: %ld collected, %ld destroyed, %ld given", run, collected,
		      (long)s_destroyed, given);
	}
	/* a give with no queue destroys */
	{
		granite_pipeline_handoff h = { NULL, 0 };
		granite_pipeline p = { (VkPipeline)(uintptr_t)7, 0 };
		s_destroyed = 0;
		granite_pipeline_handoff_give(&h, 0, NULL, 1, p, VK_NULL_HANDLE, &table);
		CHECK(s_destroyed == 1, "a give with no queue kept it");
	}

	printf("%s: granite pipeline records and handoff, %u differ\n", s_fails ? "FAIL" : "PASS", s_fails);
	return s_fails != 0;
}
