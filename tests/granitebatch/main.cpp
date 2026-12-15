// A submission's batches in C (Granite/vulkan/batch_composer.c) against the
// device code it replaced (reference.hpp, from git): random queue waits
// (binary and timeline, the same semaphore and stages waited on again),
// kept as the device keeps them now (granite_queue_waits) and flushed in,
// then command buffers and signals with batches begun between them, baked
// into submit infos and compared entry by entry. One C batch and one wait
// list serve every run, as the device keeps them.
#include <stdio.h>
#include <string.h>
#include "batch_composer.h"
#include "reference.hpp"

static unsigned log_count;
extern "C" void pgs_log(int level, const char *fmt, ...)
{
	(void)level; (void)fmt;
	log_count++;
}

static uint64_t rng = 0x853c49e6748fea9bull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static VkSemaphore handle(uint64_t v) { return reinterpret_cast<VkSemaphore>(uintptr_t(v)); }

/* the queue's waits as the device keeps them (add_queue_wait), flushed
 * into the batch */
static void recycle(void *ctx, VkSemaphore semaphore)
{
	static_cast<std::vector<VkSemaphore> *>(ctx)->push_back(semaphore);
}

static void collect_new(granite_batch &batch, granite_queue_waits &waits, const Old::QueueData &data,
                        std::vector<VkSemaphore> &recycled)
{
	for (size_t i = 0; i < data.wait_semaphores.size(); i++)
	{
		const Old::Semaphore &s = data.wait_semaphores[i];
		if (!granite_queue_waits_push(&waits, s.semaphore, s.value, data.wait_stages[i], s.timeline, s.owned))
			abort();
	}
	if (!granite_queue_waits_flush(&waits, &batch, recycle, &recycled) || waits.count)
		abort();
}

static bool same_sem(const VkSemaphoreSubmitInfo *a, const VkSemaphoreSubmitInfo *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (a[i].sType != b[i].sType || a[i].pNext != b[i].pNext || a[i].semaphore != b[i].semaphore ||
		    a[i].value != b[i].value || a[i].stageMask != b[i].stageMask || a[i].deviceIndex != b[i].deviceIndex)
			return false;
	return true;
}
static bool same_cmd(const VkCommandBufferSubmitInfo *a, const VkCommandBufferSubmitInfo *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (a[i].sType != b[i].sType || a[i].pNext != b[i].pNext || a[i].commandBuffer != b[i].commandBuffer ||
		    a[i].deviceMask != b[i].deviceMask)
			return false;
	return true;
}

int main()
{
	granite_batch batch;
	granite_queue_waits waits;
	if (!granite_batch_init(&batch) || !granite_queue_waits_init(&waits))
		return 1;
	unsigned most_waits = 0;
	const VkPipelineStageFlags2 stage_set[] = { VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
	                                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT };
	unsigned runs = 200000, differ = 0, submits_total = 0, entries = 0;

	for (unsigned run = 0; run < runs; run++)
	{
		Old::QueueData old_q;
		/* 1..15 binary semaphores, 16..31 timeline ones */
		const unsigned nwaits = rnd_n(4) ? rnd_n(6) : rnd_n(rnd_n(8) ? 40 : 400);
		for (unsigned k = 0; k < nwaits; k++)
		{
			Old::Semaphore s;
			s.timeline = rnd_n(2);
			s.semaphore = handle(s.timeline ? 16 + rnd_n(rnd_n(2) ? 3 : 16) : 1 + rnd_n(15));
			s.value = s.timeline ? rnd_n(rnd_n(2) ? 4 : 1000000) : 0;
			s.owned = !s.timeline && rnd_n(2);
			old_q.wait_semaphores.push_back(s);
			old_q.wait_stages.push_back(stage_set[rnd_n(3)]);
		}

		const Old::QueueData old_q_copy = old_q;
		Old::Helper::BatchComposer composer;
		Old::Helper::WaitSemaphores sem;
		std::vector<VkSemaphore> old_rec, new_rec;
		Old::collect_wait_semaphores(old_q, sem, old_rec);
		composer.add_wait_submissions(sem);

		granite_batch_reset(&batch);
		collect_new(batch, waits, old_q_copy, new_rec);
		if (old_q_copy.wait_semaphores.size() > most_waits)
			most_waits = unsigned(old_q_copy.wait_semaphores.size());

		/* what the device does next, and some of what it could:
		 * command buffers, signals, batches begun, in any order, never
		 * past the old composer's eight batches */
		unsigned batches = 1;
		const unsigned ops = rnd_n(4) ? rnd_n(8) : rnd_n(rnd_n(4) ? 64 : 1000);
		for (unsigned k = 0; k < ops; k++)
		{
			switch (rnd_n(rnd_n(4) ? 3 : 6))
			{
			case 0:
			case 3:
			case 4:
			{
				/* (a command buffer after a signal begins a batch) */
				if (batches == 8)
					break;
				VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t(0x1000 + rnd_n(1u << 20)));
				composer.add_command_buffer(cmd);
				if (!granite_batch_add_command_buffer(&batch, cmd))
					return 1;
				break;
			}
			case 1:
			{
				VkSemaphore s = handle(32 + rnd_n(64));
				const VkPipelineStageFlags2 st = stage_set[rnd_n(3)];
				const uint64_t v = rnd_n(2) ? 0 : (uint64_t(rnd()) << 20 | rnd());
				composer.add_signal_semaphore(s, st, v);
				if (!granite_batch_add_signal(&batch, s, st, v))
					return 1;
				break;
			}
			case 2:
			case 5:
				if (batches >= 7)
					break;
				composer.begin_batch();
				granite_batch_begin(&batch);
				break;
			}
			/* count the old composer's batches (begin can make one; a
			 * command buffer after a signal too) */
			batches = unsigned(composer.submits.size());
		}

		auto &old_submits = composer.bake();
		const VkSubmitInfo2 *new_submits = nullptr;
		const uint32_t n = granite_batch_bake(&batch, &new_submits);
		submits_total += n;
		bool bad = n != old_submits.size() || old_rec != new_rec;
		for (uint32_t i = 0; !bad && i < n; i++)
		{
			const VkSubmitInfo2 &a = old_submits[i], &b = new_submits[i];
			if (b.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO_2 || b.pNext || b.flags ||
			    a.waitSemaphoreInfoCount != b.waitSemaphoreInfoCount ||
			    a.commandBufferInfoCount != b.commandBufferInfoCount ||
			    a.signalSemaphoreInfoCount != b.signalSemaphoreInfoCount ||
			    !same_sem(a.pWaitSemaphoreInfos, b.pWaitSemaphoreInfos, a.waitSemaphoreInfoCount) ||
			    !same_sem(a.pSignalSemaphoreInfos, b.pSignalSemaphoreInfos, a.signalSemaphoreInfoCount) ||
			    !same_cmd(a.pCommandBufferInfos, b.pCommandBufferInfos, a.commandBufferInfoCount))
				bad = true;
			entries += b.waitSemaphoreInfoCount + b.commandBufferInfoCount + b.signalSemaphoreInfoCount;
		}
		if (bad && differ++ < 5)
			fprintf(stderr, "run %u differs (%u submits, old %zu)\n", run, n, old_submits.size());
	}

	/* past eight batches the C stays on the last, with a message (the old
	 * composer wrote past its arrays) */
	granite_batch_reset(&batch);
	log_count = 0;
	for (unsigned k = 0; k < 12; k++)
	{
		granite_batch_add_signal(&batch, handle(40 + k), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, k);
		granite_batch_begin(&batch);
	}
	const VkSubmitInfo2 *subs;
	if (granite_batch_bake(&batch, &subs) != 8 || subs[7].signalSemaphoreInfoCount != 5 || log_count != 5)
		differ++;

	/* waits in a later batch (the device adds them to the first only) */
	granite_batch_reset(&batch);
	granite_batch_add_wait(&batch, handle(1), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, 0);
	granite_batch_add_signal(&batch, handle(2), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
	granite_batch_begin(&batch);
	granite_batch_add_wait(&batch, handle(17), VK_PIPELINE_STAGE_2_TRANSFER_BIT, 5, 1);
	granite_batch_add_wait(&batch, handle(17), VK_PIPELINE_STAGE_2_TRANSFER_BIT, 9, 1);
	granite_batch_add_wait(&batch, handle(17), VK_PIPELINE_STAGE_2_TRANSFER_BIT, 7, 1);
	if (granite_batch_bake(&batch, &subs) != 2 || subs[1].waitSemaphoreInfoCount != 1 ||
	    subs[1].pWaitSemaphoreInfos[0].semaphore != handle(17) || subs[1].pWaitSemaphoreInfos[0].value != 9 ||
	    subs[0].pWaitSemaphoreInfos[0].semaphore != handle(1))
		differ++;

	/* an empty submission bakes to nothing */
	granite_batch_reset(&batch);
	if (granite_batch_bake(&batch, &subs) != 0)
		differ++;

	/* the waits grew only to the most a submission had */
	if (waits.capacity < most_waits || waits.capacity >= 2 * most_waits + 16)
		differ++;
	granite_batch_free(&batch);
	granite_queue_waits_free(&waits);
	printf("%s: granite submission batches, %u submissions (%u batches, %u entries), %u differ\n",
	       differ ? "FAIL" : "PASS", runs, submits_total, entries, differ);
	return differ ? 1 : 0;
}
