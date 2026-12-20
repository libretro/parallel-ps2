// queue_submit.c against the Device submission code it replaces (Old
// below, from git): random runs of command buffers submitted (some
// signalling new semaphores), waits added, submissions made that other
// queues sync to (cycles flushed first), empty submissions signalling an
// external semaphore or a fence, queue flushes, frames ended and frames
// switched; with and without timeline semaphores, with and without a
// transfer queue, with and without the frontend's queue lock. The table's
// vkQueueSubmit2, the sync pool and the frame's fence and semaphore lists
// are this test's sinks; batch_composer.c is the real one. Every call
// made, in order, with its arguments, and every semaphore and fence
// handed back, and every queue's state after each step, must match.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "queue_submit.h"
#include "VKLoader.h"

static std::vector<uint64_t> s_log;
static void put(uint64_t v) { s_log.push_back(v); }
static uint64_t s_seed;
static uint32_t rnd()
{
	s_seed = s_seed * 6364136223846793005ull + 1442695040888963407ull;
	return uint32_t(s_seed >> 33);
}

/* (each side's two frames, to name the one a call is given) */
static const granite_frame *s_frames[2];
static uint64_t frame_id(const granite_frame *f)
{
	return f == s_frames[0] ? 100 : f == s_frames[1] ? 101 : 999;
}

static uint64_t s_next_handle;
static VkResult s_result;

/* the table */
static VkResult VKAPI_CALL f_queue_submit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	put(1); put(uint64_t(queue)); put(count); put(uint64_t(fence));
	for (uint32_t i = 0; i < count; i++)
	{
		const VkSubmitInfo2 &s = submits[i];
		put(s.sType); put(uint64_t(uintptr_t(s.pNext))); put(s.flags);
		put(s.waitSemaphoreInfoCount);
		for (uint32_t j = 0; j < s.waitSemaphoreInfoCount; j++)
		{
			const VkSemaphoreSubmitInfo &w = s.pWaitSemaphoreInfos[j];
			put(w.sType); put(uint64_t(w.semaphore)); put(w.value); put(w.stageMask); put(w.deviceIndex);
		}
		put(s.commandBufferInfoCount);
		for (uint32_t j = 0; j < s.commandBufferInfoCount; j++)
		{
			const VkCommandBufferSubmitInfo &c = s.pCommandBufferInfos[j];
			put(c.sType); put(uint64_t(c.commandBuffer)); put(c.deviceMask);
		}
		put(s.signalSemaphoreInfoCount);
		for (uint32_t j = 0; j < s.signalSemaphoreInfoCount; j++)
		{
			const VkSemaphoreSubmitInfo &w = s.pSignalSemaphoreInfos[j];
			put(w.sType); put(uint64_t(w.semaphore)); put(w.value); put(w.stageMask); put(w.deviceIndex);
		}
	}
	return s_result;
}

/* the device's other parts */
extern "C" {
VkFence granite_sync_pool_fence(granite_sync_pool *) { put(2); return VkFence(++s_next_handle); }
VkSemaphore granite_sync_pool_semaphore(granite_sync_pool *) { put(3); return VkSemaphore(++s_next_handle); }
int granite_frame_push_fence(granite_frame *f, VkFence fence) { put(4); put(frame_id(f)); put(uint64_t(fence)); return 1; }
int granite_frame_push_recycled_semaphore(granite_frame *f, VkSemaphore s) { put(5); put(frame_id(f)); put(uint64_t(s)); return 1; }
}

/* (the messages, by level: a failed submission's on both sides) */
extern "C" void pgs_log(int level, const char *fmt, ...) { put(8); put(uint64_t(level)); (void)fmt; }

static void lock_cb(void *user) { put(6); put(uint64_t(uintptr_t(user))); }
static void unlock_cb(void *user) { put(7); put(uint64_t(uintptr_t(user))); }

#define LOGE(...) pgs_log(3, __VA_ARGS__)
#define compat_ctz(x) unsigned(__builtin_ctz(x))

namespace Old
{
struct Semaphore
{
	VkSemaphore semaphore = VK_NULL_HANDLE;
	uint64_t value = 0;
	bool timeline = false;
	bool signalled = false;
	bool owned = false;

	explicit operator bool() const
	{
		return semaphore != VK_NULL_HANDLE;
	}
};

enum QueueIndices { QUEUE_INDEX_GRAPHICS, QUEUE_INDEX_TRANSFER, QUEUE_INDEX_COUNT };
static const QueueIndices queue_flush_order[] = {
	QUEUE_INDEX_TRANSFER,
	QUEUE_INDEX_GRAPHICS,
};

/* (only the VkCommandBuffer of an ended command buffer was used) */
struct Cmd
{
	VkCommandBuffer cmd;
	VkCommandBuffer get_command_buffer() const { return cmd; }
};

struct Device
{
	struct PerFrame
	{
		granite_frame state;
		std::vector<Cmd *> submissions[QUEUE_INDEX_COUNT];
	};
	PerFrame frames[2];
	unsigned frame_context_index = 0;
	PerFrame &frame() { return frames[frame_context_index]; }

	struct QueueData
	{
		granite_queue_waits waits = {}; /* (batch_composer.h) */
		bool need_fence = false;

		VkSemaphore timeline_semaphore = VK_NULL_HANDLE;
		uint64_t current_timeline = 0;
		uint32_t implicit_sync_to_queues = 0;
		uint32_t has_incoming_queue_dependencies = 0;
	} queue_data[QUEUE_INDEX_COUNT];

	struct InternalFence
	{
		VkFence fence;
		VkSemaphore timeline;
		uint64_t value;
	};

	struct { struct { bool timelineSemaphore; } vk12_features; } ext;
	struct { VkQueue queues[QUEUE_INDEX_COUNT]; } queue_info;
	struct { granite_sync_pool sync; } managers;
	VulkanDeviceTable *table;
	granite_batch batch;
	void (*queue_lock_callback)(void *user) = nullptr;
	void (*queue_unlock_callback)(void *user) = nullptr;
	void *queue_lock_user = nullptr;

	Device()
	{
		memset(&frames[0].state, 0, sizeof(frames[0].state));
		memset(&frames[1].state, 0, sizeof(frames[1].state));
		granite_batch_init(&batch);
		for (auto &data : queue_data)
			granite_queue_waits_init(&data.waits);
	}
	~Device()
	{
		granite_batch_free(&batch);
		for (auto &data : queue_data)
			granite_queue_waits_free(&data.waits);
	}

	Semaphore request_legacy_semaphore()
	{
		Semaphore ret;
		ret.semaphore = granite_sync_pool_semaphore(&managers.sync);
		ret.owned = true;
		return ret;
	}

	void add_wait_semaphore_nolock(QueueIndices physical_type, Semaphore semaphore,
	                               VkPipelineStageFlags2 stages, bool flush)
	{
		if (flush)
			flush_frame_nolock(physical_type);
		auto &data = queue_data[physical_type];
		add_queue_wait(data, semaphore, stages);
		data.need_fence = true;
	}

	void add_queue_wait(QueueData &data, const Semaphore &semaphore, VkPipelineStageFlags2 stages)
	{
		if (!granite_queue_waits_push(&data.waits, semaphore.semaphore, semaphore.value, stages,
		                              semaphore.timeline, semaphore.owned))
			LOGE("Out of memory for a queue's waits.\n");
	}

	void submit_and_sync_to_queues(Cmd *cmd, QueueIndices physical_type, uint32_t sync_to_queues)
	{
		auto &data = queue_data[physical_type];

		// Resolve obvious cycles.
		uint32_t cycle_queues = queue_data[physical_type].has_incoming_queue_dependencies & sync_to_queues;
		for (; cycle_queues; cycle_queues &= cycle_queues - 1)
			flush_frame_nolock(QueueIndices(compat_ctz(cycle_queues)));

		submit_nolock(cmd, physical_type, 0, nullptr);

		// Avoid self-sync which causes a loop.
		sync_to_queues &= ~(1u << physical_type);
		data.implicit_sync_to_queues |= sync_to_queues;
		for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
			queue_data[compat_ctz(bits)].has_incoming_queue_dependencies |= 1u << physical_type;
	}

	void submit_nolock(Cmd *cmd, QueueIndices physical_type, unsigned semaphore_count, Semaphore *semaphores)
	{
		auto &submissions = frame().submissions[physical_type];
		submissions.push_back(cmd);

		if (semaphore_count)
			submit_queue(physical_type, nullptr, nullptr, semaphore_count, semaphores);
	}

	void submit_empty_nolock(QueueIndices physical_type, Semaphore *semaphore)
	{
		submit_queue(physical_type, nullptr, semaphore, 0, nullptr);
	}

	void submit_empty_inner(QueueIndices physical_type, InternalFence *fence,
	                        Semaphore *external_semaphore,
	                        unsigned semaphore_count, Semaphore *semaphores)
	{
		auto &data = queue_data[physical_type];
		VkSemaphore timeline_semaphore = data.timeline_semaphore;
		uint64_t timeline_value = ++data.current_timeline;
		VkQueue queue = queue_info.queues[physical_type];
		frame().state.timeline_fences[physical_type] = data.current_timeline;

		// Add external wait semaphores.
		granite_batch_reset(&batch);
		if (!granite_queue_waits_flush(&data.waits, &batch, recycle_waited_semaphore, &frame()))
			LOGE("Out of memory for a submission's waits.\n");

		emit_queue_signals(external_semaphore,
		                   timeline_semaphore, timeline_value,
		                   fence, semaphore_count, semaphores);

		VkFence cleared_fence = !fence || ext.vk12_features.timelineSemaphore ? VK_NULL_HANDLE :
		                        fence->fence ? fence->fence : granite_sync_pool_fence(&managers.sync);
		if (fence)
			fence->fence = cleared_fence;

		auto result = submit_batches(queue, cleared_fence);

		emit_implicit_sync_to_queues(physical_type);

		if (result != VK_SUCCESS)
			LOGE("vkQueueSubmit2 failed (code: %d).\n", int(result));

		if (!ext.vk12_features.timelineSemaphore)
			data.need_fence = true;
	}

	static void recycle_waited_semaphore(void *frame, VkSemaphore semaphore)
	{
		granite_frame_push_recycled_semaphore(&static_cast<PerFrame *>(frame)->state, semaphore);
	}

	void emit_implicit_sync_to_queues(QueueIndices physical_type)
	{
		auto &data = queue_data[physical_type];
		auto sync_to_queues = data.implicit_sync_to_queues;
		// Clear this early to avoid infinite recursion.
		data.implicit_sync_to_queues = 0;

		if (ext.vk12_features.timelineSemaphore)
		{
			for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
			{
				auto queue_index = QueueIndices(compat_ctz(bits));
				Semaphore sem;
				sem.semaphore = data.timeline_semaphore;
				sem.value = data.current_timeline;
				sem.timeline = true;
				sem.signalled = true;

				auto &dependee = queue_data[queue_index];
				add_queue_wait(dependee, sem, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
				dependee.has_incoming_queue_dependencies &= ~(1u << physical_type);
			}
		}
		else
		{
			for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
			{
				auto sem = request_legacy_semaphore();
				submit_empty_inner(physical_type, nullptr, &sem, 0, nullptr);

				auto queue_index = QueueIndices(compat_ctz(bits));

				add_queue_wait(queue_data[queue_index], sem, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
				queue_data[queue_index].has_incoming_queue_dependencies &= ~(1u << physical_type);
			}
		}
	}

	void emit_queue_signals(Semaphore *external_semaphore,
	                        VkSemaphore sem, uint64_t timeline, InternalFence *fence,
	                        unsigned semaphore_count, Semaphore *semaphores)
	{
		if (external_semaphore)
		{
			external_semaphore->signalled = true;
			granite_batch_add_signal(&batch, external_semaphore->semaphore,
			                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			                         external_semaphore->timeline ? external_semaphore->value : 0);

			granite_batch_begin(&batch);
		}

		if (ext.vk12_features.timelineSemaphore)
		{
			granite_batch_add_signal(&batch, sem, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timeline);

			if (fence)
			{
				fence->timeline = sem;
				fence->value = timeline;
				fence->fence = VK_NULL_HANDLE;
			}

			for (unsigned i = 0; i < semaphore_count; i++)
			{
				semaphores[i] = Semaphore();
				semaphores[i].semaphore = sem;
				semaphores[i].value = timeline;
				semaphores[i].timeline = true;
				semaphores[i].signalled = true;
			}
		}
		else
		{
			if (fence)
			{
				fence->timeline = VK_NULL_HANDLE;
				fence->value = 0;
			}

			for (unsigned i = 0; i < semaphore_count; i++)
			{
				VkSemaphore cleared_semaphore = granite_sync_pool_semaphore(&managers.sync);
				granite_batch_add_signal(&batch, cleared_semaphore, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0);
				semaphores[i] = Semaphore();
				semaphores[i].semaphore = cleared_semaphore;
				semaphores[i].signalled = true;
				semaphores[i].owned = true;
			}
		}
	}

	VkResult queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
	{
		return table->vkQueueSubmit2(queue, count, submits, fence);
	}

	VkResult submit_batches(VkQueue queue, VkFence fence)
	{
		const VkSubmitInfo2 *submits = nullptr;
		const uint32_t count = granite_batch_bake(&batch, &submits);
		if (queue_lock_callback)
			queue_lock_callback(queue_lock_user);

		VkResult result = queue_submit(queue, count, submits, fence);

		if (queue_unlock_callback)
			queue_unlock_callback(queue_lock_user);

		return result;
	}

	void submit_queue(QueueIndices physical_type, InternalFence *fence,
	                  Semaphore *external_semaphore = nullptr,
	                  unsigned semaphore_count = 0, Semaphore *semaphores = nullptr)
	{
		auto &data = queue_data[physical_type];
		for (uint32_t bits = data.has_incoming_queue_dependencies; bits; bits &= bits - 1)
			submit_queue(QueueIndices(compat_ctz(bits)), nullptr);

		auto &submissions = frame().submissions[physical_type];

		if (submissions.empty())
		{
			if (fence || semaphore_count || external_semaphore || data.implicit_sync_to_queues || data.waits.count)
				submit_empty_inner(physical_type, fence, external_semaphore, semaphore_count, semaphores);
			return;
		}

		VkSemaphore timeline_semaphore = data.timeline_semaphore;
		uint64_t timeline_value = ++data.current_timeline;

		VkQueue queue = queue_info.queues[physical_type];
		frame().state.timeline_fences[physical_type] = data.current_timeline;

		granite_batch_reset(&batch);
		if (!granite_queue_waits_flush(&data.waits, &batch, recycle_waited_semaphore, &frame()))
			LOGE("Out of memory for a submission's waits.\n");

		for (size_t i = 0, submissions_size = submissions.size(); i < submissions_size; i++)
			if (!granite_batch_add_command_buffer(&batch, submissions[i]->get_command_buffer()))
				LOGE("Out of memory for a submission's command buffers.\n");

		VkFence cleared_fence = !fence || ext.vk12_features.timelineSemaphore ? VK_NULL_HANDLE :
		                        fence->fence ? fence->fence : granite_sync_pool_fence(&managers.sync);

		if (fence)
			fence->fence = cleared_fence;

		emit_queue_signals(external_semaphore, timeline_semaphore, timeline_value,
		                   fence, semaphore_count, semaphores);

		auto result = submit_batches(queue, cleared_fence);

		if (result != VK_SUCCESS)
			LOGE("vkQueueSubmit2 failed (code: %d).\n", int(result));

		for (auto *c : submissions)
			delete c;
		submissions.clear();

		emit_implicit_sync_to_queues(physical_type);

		if (!ext.vk12_features.timelineSemaphore)
			data.need_fence = true;
	}

	void flush_frame_nolock(QueueIndices physical_type)
	{
		if (queue_info.queues[physical_type] != VK_NULL_HANDLE)
			submit_queue(physical_type, nullptr);
	}

	void end_frame_nolock()
	{
		flush_frame_nolock();

		for (auto &i : queue_flush_order)
		{
			if (queue_data[i].need_fence ||
			    !frame().submissions[i].empty())
			{
				InternalFence fence = {};
				submit_queue(i, &fence);
				if (fence.fence != VK_NULL_HANDLE)
					granite_frame_push_fence(&frame().state, fence.fence);
				queue_data[i].need_fence = false;
			}
		}
	}

	void flush_frame_nolock()
	{
		for (auto &i : queue_flush_order)
			flush_frame_nolock(i);
	}
};
}

/* the C side, held as the device holds it */
struct New
{
	granite_frame frames[2];
	unsigned frame_context_index = 0;
	granite_submitter s;
	granite_frame *frame() { return &frames[frame_context_index]; }

	New()
	{
		memset(frames, 0, sizeof(frames));
		for (auto &f : frames)
			for (unsigned q = 0; q < GRANITE_QUEUE_COUNT; q++)
			{
				f.submissions_capacity[q] = 256;
				f.submissions[q] = static_cast<VkCommandBuffer *>(calloc(256, sizeof(VkCommandBuffer)));
			}
		granite_submitter_init(&s);
	}
	~New()
	{
		granite_submitter_free(&s);
		for (auto &f : frames)
			for (unsigned q = 0; q < GRANITE_QUEUE_COUNT; q++)
				free(f.submissions[q]);
	}
	/* (Device::submit_nolock) */
	void submit(VkCommandBuffer cmd, unsigned queue, unsigned count, granite_semaphore *semaphores)
	{
		granite_frame *f = frame();
		f->submissions[queue][f->num_submissions[queue]++] = cmd;
		if (count)
			granite_submitter_submit(&s, f, queue, nullptr, nullptr, count, semaphores);
	}
};

static void put_sem(VkSemaphore s, uint64_t v, bool t, bool sig, bool own)
{
	put(50); put(uint64_t(s)); put(v); put(t); put(sig); put(own);
}

static void put_old_state(Old::Device &d)
{
	put(60);
	for (unsigned q = 0; q < 2; q++)
	{
		auto &data = d.queue_data[q];
		put(data.need_fence); put(uint64_t(data.timeline_semaphore)); put(data.current_timeline);
		put(data.implicit_sync_to_queues); put(data.has_incoming_queue_dependencies); put(data.waits.count);
		put(d.frame().submissions[q].size()); put(d.frame().state.timeline_fences[q]);
		put(d.frames[0].state.timeline_fences[q]); put(d.frames[1].state.timeline_fences[q]);
	}
}

static void put_new_state(New &n)
{
	put(60);
	for (unsigned q = 0; q < 2; q++)
	{
		auto &data = n.s.queue[q];
		put(data.need_fence != 0); put(uint64_t(data.timeline_semaphore)); put(data.current_timeline);
		put(data.implicit_sync_to_queues); put(data.has_incoming_queue_dependencies); put(data.waits.count);
		put(n.frame()->num_submissions[q]); put(n.frame()->timeline_fences[q]);
		put(n.frames[0].timeline_fences[q]); put(n.frames[1].timeline_fences[q]);
	}
}

struct Op
{
	unsigned kind, queue, count, sync, flags;
	uint64_t value;
};

static std::vector<Op> make_ops(unsigned n, bool timeline, bool transfer)
{
	std::vector<Op> ops;
	for (unsigned i = 0; i < n; i++)
	{
		Op op;
		op.kind = rnd() % 9;
		op.queue = transfer ? rnd() % 2 : 0;
		op.count = rnd() % 4 == 0 ? 1 + rnd() % 3 : 0;
		op.sync = rnd() % 4;
		op.flags = rnd();
		op.value = 1 + rnd() % 1000;
		/* (with timelines no fence is given: the device's own, as end_frame
		 * and the fence requests make them) */
		(void)timeline;
		ops.push_back(op);
	}
	return ops;
}

static VkSemaphore fresh_semaphore() { return VkSemaphore(++s_next_handle); }

static std::vector<uint64_t> run_old(const std::vector<Op> &ops, bool timeline, bool transfer, bool locked, VulkanDeviceTable *table)
{
	s_log.clear();
	s_next_handle = 0x1000;
	Old::Device d;
	s_frames[0] = &d.frames[0].state;
	s_frames[1] = &d.frames[1].state;
	d.table = table;
	d.ext.vk12_features.timelineSemaphore = timeline;
	d.queue_info.queues[0] = VkQueue(uintptr_t(0x51));
	d.queue_info.queues[1] = transfer ? VkQueue(uintptr_t(0x52)) : VK_NULL_HANDLE;
	if (timeline)
	{
		d.queue_data[0].timeline_semaphore = VkSemaphore(0x71);
		d.queue_data[1].timeline_semaphore = VkSemaphore(0x72);
	}
	if (locked)
	{
		d.queue_lock_callback = lock_cb;
		d.queue_unlock_callback = unlock_cb;
		d.queue_lock_user = reinterpret_cast<void *>(uintptr_t(0x99));
	}
	uint64_t cmds = 0x10000;
	for (const Op &op : ops)
	{
		const auto q = Old::QueueIndices(op.queue);
		s_result = op.flags % 23 == 0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
		put(40); put(op.kind);
		switch (op.kind)
		{
		case 0: case 1:
		{
			Old::Semaphore sems[4];
			d.submit_nolock(new Old::Cmd{ VkCommandBuffer(uintptr_t(++cmds)) }, q, op.count, sems);
			for (unsigned i = 0; i < op.count; i++)
				put_sem(sems[i].semaphore, sems[i].value, sems[i].timeline, sems[i].signalled, sems[i].owned);
			break;
		}
		case 2:
		{
			Old::Semaphore sem;
			sem.semaphore = fresh_semaphore();
			sem.timeline = timeline && (op.flags & 1);
			sem.value = sem.timeline ? op.value : 0;
			sem.owned = !sem.timeline && (op.flags & 2);
			d.add_wait_semaphore_nolock(q, sem, VkPipelineStageFlags2(1ull << (op.flags % 40)), (op.flags & 4) != 0);
			break;
		}
		case 3:
		{
			uint32_t sync = transfer ? op.sync : op.sync & 1;
			d.submit_and_sync_to_queues(new Old::Cmd{ VkCommandBuffer(uintptr_t(++cmds)) }, q, sync);
			break;
		}
		case 4:
		{
			Old::Semaphore sem;
			sem.semaphore = fresh_semaphore();
			sem.timeline = timeline && (op.flags & 1);
			sem.value = op.value; /* (a binary one's is not to be signalled) */
			sem.owned = true;
			d.submit_empty_nolock(q, &sem);
			put_sem(sem.semaphore, sem.value, sem.timeline, sem.signalled, sem.owned);
			break;
		}
		case 5:
		{
			Old::Device::InternalFence fence = {};
			fence.fence = (op.flags & 1) && !timeline ? VkFence(uintptr_t(0x900 + op.value)) : VK_NULL_HANDLE;
			/* (submit_empty_signal, with the fence it hands back seen) */
			d.submit_queue(q, &fence, nullptr, 0, nullptr);
			put(51); put(uint64_t(fence.fence)); put(uint64_t(fence.timeline)); put(fence.value);
			break;
		}
		case 6:
			d.flush_frame_nolock(q);
			break;
		case 7:
			d.flush_frame_nolock();
			break;
		case 8:
			d.end_frame_nolock();
			if (op.flags & 1)
				d.frame_context_index ^= 1;
			break;
		}
		put_old_state(d);
	}
	d.end_frame_nolock();
	put_old_state(d);
	for (auto &f : d.frames)
		for (auto &list : f.submissions)
			for (auto *c : list)
				delete c;
	return s_log;
}

static std::vector<uint64_t> run_new(const std::vector<Op> &ops, bool timeline, bool transfer, bool locked, VulkanDeviceTable *table)
{
	s_log.clear();
	s_next_handle = 0x1000;
	New n;
	s_frames[0] = &n.frames[0];
	s_frames[1] = &n.frames[1];
	n.s.table = table;
	n.s.timeline = timeline;
	n.s.queues[0] = VkQueue(uintptr_t(0x51));
	n.s.queues[1] = transfer ? VkQueue(uintptr_t(0x52)) : VK_NULL_HANDLE;
	if (timeline)
	{
		n.s.queue[0].timeline_semaphore = VkSemaphore(0x71);
		n.s.queue[1].timeline_semaphore = VkSemaphore(0x72);
	}
	if (locked)
	{
		n.s.lock = lock_cb;
		n.s.unlock = unlock_cb;
		n.s.lock_user = reinterpret_cast<void *>(uintptr_t(0x99));
	}
	uint64_t cmds = 0x10000;
	for (const Op &op : ops)
	{
		const unsigned q = op.queue;
		s_result = op.flags % 23 == 0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
		put(40); put(op.kind);
		switch (op.kind)
		{
		case 0: case 1:
		{
			granite_semaphore sems[4] = {};
			n.submit(VkCommandBuffer(uintptr_t(++cmds)), q, op.count, sems);
			for (unsigned i = 0; i < op.count; i++)
				put_sem(sems[i].semaphore, sems[i].value, sems[i].timeline, sems[i].signalled, sems[i].owned);
			break;
		}
		case 2:
		{
			granite_semaphore sem = {};
			sem.semaphore = fresh_semaphore();
			sem.timeline = timeline && (op.flags & 1);
			sem.value = sem.timeline ? op.value : 0;
			sem.owned = !sem.timeline && (op.flags & 2);
			/* (Device::add_wait_semaphore_nolock) */
			if (op.flags & 4)
				granite_submitter_flush(&n.s, n.frame(), q);
			granite_submitter_add_wait(&n.s, q, &sem, VkPipelineStageFlags2(1ull << (op.flags % 40)));
			n.s.queue[q].need_fence = 1;
			break;
		}
		case 3:
		{
			uint32_t sync = transfer ? op.sync : op.sync & 1;
			granite_submitter_resolve_cycles(&n.s, n.frame(), q, sync);
			n.submit(VkCommandBuffer(uintptr_t(++cmds)), q, 0, nullptr);
			granite_submitter_mark_sync(&n.s, q, sync);
			break;
		}
		case 4:
		{
			granite_semaphore sem = {};
			sem.semaphore = fresh_semaphore();
			sem.timeline = timeline && (op.flags & 1);
			sem.value = op.value; /* (a binary one's is not to be signalled) */
			sem.owned = 1;
			granite_submitter_submit(&n.s, n.frame(), q, nullptr, &sem, 0, nullptr);
			put_sem(sem.semaphore, sem.value, sem.timeline, sem.signalled, sem.owned);
			break;
		}
		case 5:
		{
			granite_fence_signal fence = {};
			fence.fence = (op.flags & 1) && !timeline ? VkFence(uintptr_t(0x900 + op.value)) : VK_NULL_HANDLE;
			granite_submitter_submit(&n.s, n.frame(), q, &fence, nullptr, 0, nullptr);
			put(51); put(uint64_t(fence.fence)); put(uint64_t(fence.timeline)); put(fence.value);
			break;
		}
		case 6:
			granite_submitter_flush(&n.s, n.frame(), q);
			break;
		case 7:
			granite_submitter_flush_all(&n.s, n.frame());
			break;
		case 8:
			granite_submitter_end_frame(&n.s, n.frame());
			if (op.flags & 1)
				n.frame_context_index ^= 1;
			break;
		}
		put_new_state(n);
	}
	granite_submitter_end_frame(&n.s, n.frame());
	put_new_state(n);
	return s_log;
}

int main(int argc, char **argv)
{
	unsigned runs = argc > 1 ? unsigned(atoi(argv[1])) : 3000;
	VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkQueueSubmit2 = f_queue_submit2;
	unsigned failures = 0;
	size_t calls = 0;
	for (unsigned run = 0; run < runs; run++)
	{
		const bool timeline = run & 1, transfer = (run & 2) != 0, locked = (run & 4) != 0;
		s_seed = 0x9e3779b97f4a7c15ull ^ run;
		const std::vector<Op> ops = make_ops(1 + rnd() % 80, timeline, transfer);
		const std::vector<uint64_t> a = run_old(ops, timeline, transfer, locked, &table);
		const std::vector<uint64_t> b = run_new(ops, timeline, transfer, locked, &table);
		calls += a.size();
		if (a != b)
		{
			size_t at = 0;
			while (at < a.size() && at < b.size() && a[at] == b[at])
				at++;
			printf("run %u (timeline %d, transfer %d): differs at %zu of %zu/%zu\n", run, timeline, transfer, at,
			       a.size(), b.size());
			if (++failures > 5)
				break;
		}
	}
	if (failures)
	{
		printf("granitequeuesubmit: FAILED\n");
		return 1;
	}
	printf("granitequeuesubmit: %u runs, %zu logged values, the same: ok\n", runs, calls);
	return 0;
}
