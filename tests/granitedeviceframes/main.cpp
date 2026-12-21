// device_frames.c against the Device code it replaces (Old below, from
// git): random runs of command buffers requested on random threads and
// queues, submitted (some signalling semaphores), discarded or submitted
// with other queues syncing to them; semaphores made, released, waited on
// and turned into timeline values; waits added with and without a flush;
// frames flushed, advanced, waited idle and made again with another
// count; with and without timeline semaphores and the queue lock. The
// frames, the submitter, the command pools and recording, the upload
// pools, memory and caches are this test's sinks; slot_pool.c and the
// eventcount are the real ones. Every call made, in order, with its
// arguments (frames named by the order they were made and their index,
// command buffers by their VkCommandBuffer), every semaphore handed back,
// and the frame index and outstanding count after each step must match.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <vector>
#include "device_frames.h"
#include "object_cache.h"
#include "VKLoader.h"

static std::vector<uint64_t> s_log;
static void put(uint64_t v) { s_log.push_back(v); }
static uint64_t s_seed;
static uint32_t rnd()
{
	s_seed = s_seed * 6364136223846793005ull + 1442695040888963407ull;
	return uint32_t(s_seed >> 33);
}
static uint64_t s_handles;

/* frames named by when they were made */
static std::map<const granite_frame *, uint64_t> s_frame_ids;
static uint64_t s_frames_made;
static uint64_t fid(const granite_frame *f)
{
	auto it = s_frame_ids.find(f);
	return it == s_frame_ids.end() ? 999999 : it->second;
}
/* a command pool by its frame, queue and thread */
static uint64_t pool_id(const granite_command_pool *p)
{
	for (auto &kv : s_frame_ids)
		for (unsigned q = 0; q < GRANITE_QUEUE_COUNT; q++)
		{
			const granite_frame *f = kv.first;
			if (f->cmd_pools[q] && p >= f->cmd_pools[q] && p < f->cmd_pools[q] + f->num_cmd_pools)
				return kv.second * 1000 + q * 100 + uint64_t(p - f->cmd_pools[q]);
		}
	return 999999;
}

/* the table */
static VkResult VKAPI_CALL f_begin(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
	put(1); put(uint64_t(uintptr_t(cmd))); put(info->sType); put(info->flags); put(uint64_t(uintptr_t(info->pNext)));
	return VK_SUCCESS;
}
static VkResult s_idle_result;
static VkResult VKAPI_CALL f_wait_idle(VkDevice d) { put(2); put(uint64_t(uintptr_t(d))); return s_idle_result; }
static VkResult VKAPI_CALL f_create_semaphore(VkDevice d, const VkSemaphoreCreateInfo *info, const VkAllocationCallbacks *,
                                              VkSemaphore *s)
{
	const VkSemaphoreTypeCreateInfo *t = static_cast<const VkSemaphoreTypeCreateInfo *>(info->pNext);
	put(3); put(uint64_t(uintptr_t(d))); put(info->sType); put(info->flags);
	put(t->sType); put(uint64_t(uintptr_t(t->pNext))); put(t->semaphoreType); put(t->initialValue);
	if (rnd() % 7 == 0)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*s = VkSemaphore(++s_handles);
	return VK_SUCCESS;
}
static VkResult VKAPI_CALL f_wait_semaphores(VkDevice d, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
	put(4); put(uint64_t(uintptr_t(d))); put(info->sType); put(info->flags); put(info->semaphoreCount); put(timeout);
	put(uint64_t(info->pSemaphores[0])); put(info->pValues[0]);
	return VK_SUCCESS;
}

/* the frames' and the submitter's parts */
extern "C" {
int granite_frame_init(granite_frame *f, const granite_frame_device *dev, unsigned index, unsigned num_threads,
                       const uint32_t *families, const VkSemaphore *timelines)
{
	memset(f, 0, sizeof(*f));
	s_frame_ids[f] = ++s_frames_made;
	put(10); put(fid(f)); put(index); put(num_threads);
	put(uint64_t(uintptr_t(dev->device))); put(uint64_t(uintptr_t(dev->table))); put(uint64_t(uintptr_t(dev->sync)));
	put(uint64_t(uintptr_t(dev->memory))); put(uint64_t(uintptr_t(dev->ubo))); put(uint64_t(uintptr_t(dev->staging)));
	put(dev->handed_back != nullptr); put(dev->timeline);
	for (unsigned q = 0; q < GRANITE_QUEUE_COUNT; q++)
	{
		put(families[q]); put(uint64_t(timelines[q]));
		f->cmd_pools[q] = static_cast<granite_command_pool *>(calloc(num_threads, sizeof(granite_command_pool)));
		f->timeline_semaphores[q] = timelines[q];
	}
	f->num_cmd_pools = num_threads;
	return rnd() % 11 != 0;
}
void granite_frame_deinit(granite_frame *f)
{
	put(11); put(fid(f));
	for (unsigned q = 0; q < GRANITE_QUEUE_COUNT; q++)
		free(f->cmd_pools[q]);
	s_frame_ids.erase(f);
}
void granite_frame_drain(granite_frame *f) { put(12); put(fid(f)); }
void granite_frame_begin(granite_frame *f) { put(13); put(fid(f)); }
void granite_frame_trim(granite_frame *f) { put(14); put(fid(f)); }
int granite_frame_push_submission(granite_frame *f, unsigned q, VkCommandBuffer cmd)
{
	put(15); put(fid(f)); put(q); put(uint64_t(uintptr_t(cmd)));
	return 1;
}
void granite_handed_back_init(granite_handed_back *h) { memset((void *)h, 0, sizeof(*h)); put(16); }
void granite_handed_back_free(granite_handed_back *) { put(17); }
/* (which list by its place in the struct) */
static const granite_handed_back *s_handed[2];
int granite_deferred_list_push(granite_deferred_list *list, const void *value)
{
	put(18);
	for (int side = 0; side < 2; side++)
		if (s_handed[side] && (const char *)list >= (const char *)s_handed[side] &&
		    (const char *)list < (const char *)(s_handed[side] + 1))
			put(uint64_t((const char *)list - (const char *)s_handed[side]));
	put(uint64_t(*static_cast<const VkSemaphore *>(value)));
	return 1;
}
int granite_submitter_init(granite_submitter *s) { memset(s, 0, sizeof(*s)); put(20); return 1; }
void granite_submitter_free(granite_submitter *) { put(21); }
void granite_submitter_add_wait(granite_submitter *, unsigned q, const granite_semaphore *sem, VkPipelineStageFlags2 st)
{
	put(22); put(q); put(uint64_t(sem->semaphore)); put(sem->value); put(sem->timeline); put(sem->signalled);
	put(sem->owned); put(st);
}
void granite_submitter_submit(granite_submitter *s, granite_frame *f, unsigned q, granite_fence_signal *fence,
                              granite_semaphore *ext, unsigned count, granite_semaphore *sems)
{
	put(23); put(fid(f)); put(q); put(fence != nullptr); put(ext != nullptr); put(count);
	for (unsigned i = 0; i < count; i++)
	{
		sems[i].semaphore = VkSemaphore(++s_handles);
		sems[i].signalled = 1;
		sems[i].timeline = uint8_t(s->timeline);
	}
}
void granite_submitter_flush(granite_submitter *, granite_frame *f, unsigned q) { put(24); put(fid(f)); put(q); }
void granite_submitter_flush_all(granite_submitter *, granite_frame *f) { put(25); put(fid(f)); }
void granite_submitter_end_frame(granite_submitter *, granite_frame *f) { put(26); put(fid(f)); }
void granite_submitter_resolve_cycles(granite_submitter *, granite_frame *f, unsigned q, uint32_t sync)
{
	put(27); put(fid(f)); put(q); put(sync);
}
void granite_submitter_mark_sync(granite_submitter *, unsigned q, uint32_t sync) { put(28); put(q); put(sync); }
VkCommandBuffer granite_command_pool_request(granite_command_pool *p)
{
	put(30); put(pool_id(p));
	return VkCommandBuffer(uintptr_t(++s_handles));
}
void granite_cmdbuf_init(granite_cmdbuf *cmd, const struct VulkanDeviceTable *table, VkDevice device,
                         VkCommandBuffer vk_cmd, int type, VkPipelineCache cache, uint32_t tag,
                         const granite_pipeline_builder *builder, const granite_cmdbuf_hooks *hooks,
                         const VkSampler *samplers, const unsigned *frame_index, int markers)
{
	put(31); put(uint64_t(uintptr_t(table))); put(uint64_t(uintptr_t(device))); put(uint64_t(uintptr_t(vk_cmd)));
	put(uint64_t(type)); put(uint64_t(cache)); put(tag); put(uint64_t(uintptr_t(builder))); put(uint64_t(uintptr_t(hooks)));
	put(uint64_t(uintptr_t(samplers))); put(*frame_index); put(uint64_t(markers));
	cmd->cmd = vk_cmd;
	cmd->type = type;
	cmd->table = table;
}
void granite_cmdbuf_end(granite_cmdbuf *cmd) { put(32); put(uint64_t(uintptr_t(cmd->cmd))); }
void granite_block_list_clear(granite_block_list *) { put(33); }
void granite_buffer_pool_clear(granite_buffer_pool *pool, void (*)(void *, void *), void *)
{
	put(34); put(uint64_t(uintptr_t(pool)));
}
void granite_device_allocator_garbage_collect(granite_device_allocator *a) { put(35); put(uint64_t(uintptr_t(a))); }
int granite_caches_begin_frame(granite_object_caches *, uint32_t index) { put(36); put(index); return 1; }
VkSemaphore granite_sync_pool_semaphore(granite_sync_pool *pool)
{
	put(37); put(uint64_t(uintptr_t(pool)));
	return VkSemaphore(++s_handles);
}
void pgs_log(int level, const char *, ...) { put(40); put(uint64_t(level)); }
}

static void lock_cb(void *user) { put(50); put(uint64_t(uintptr_t(user))); }
static void unlock_cb(void *user) { put(51); put(uint64_t(uintptr_t(user))); }

/* the device's other parts, the same objects on both sides */
static VulkanDeviceTable s_table;
static granite_sync_pool s_sync;
static granite_device_allocator s_memory;
static granite_buffer_pool s_ubo, s_staging;
static granite_object_caches s_caches;
static granite_pipeline_builder s_builder;
static granite_cmdbuf_hooks s_hooks;
static VkSampler s_samplers[GRANITE_STOCK_SAMPLER_COUNT];
static const VkDevice DEV = VkDevice(uintptr_t(0x4242));

#define LOGE(...) pgs_log(3, __VA_ARGS__)

namespace Old
{
typedef granite_semaphore Semaphore;
enum QueueIndices { QUEUE_INDEX_GRAPHICS, QUEUE_INDEX_TRANSFER, QUEUE_INDEX_COUNT };

/* Device's frames, counter, command buffers, submissions and semaphores
 * as they were (device.cpp, from git) */
struct Device
{
	const VulkanDeviceTable *table = &s_table;
	VkDevice device = DEV;
	unsigned num_thread_indices = 1;
	struct { uint32_t family_indices[QUEUE_INDEX_COUNT]; VkQueue queues[QUEUE_INDEX_COUNT]; } queue_info = {};
	struct { struct { bool timelineSemaphore; } vk12_features; struct { uint32_t minSubgroupSize, maxSubgroupSize; } vk13_props; } ext = {};
	VkPipelineCache legacy_pipeline_cache = VK_NULL_HANDLE;
	bool debug_marker_sensitive = false;
	bool consumes_debug_markers() const { return debug_marker_sensitive; }
	struct { granite_slot_pool command_buffers; } handle_pool;
	struct { granite_sync_pool &sync; granite_device_allocator &memory; granite_buffer_pool &ubo, &staging; } managers =
		{ s_sync, s_memory, s_ubo, s_staging };
	granite_object_caches &caches = s_caches;
	struct
	{
		retro_atomic_int_t counter;
		retro_eventcount_t drained;
		bool drained_ok = false;
	} lock;
	struct HandedBack
	{
		granite_handed_back lists;
		HandedBack() { granite_handed_back_init(&lists); }
		~HandedBack() { granite_handed_back_free(&lists); }
	} deferred;
	granite_frame_device frame_device = {};
	struct PerFrame
	{
		PerFrame(Device *device_, unsigned frame_index_)
		{
			uint32_t families[QUEUE_INDEX_COUNT];
			VkSemaphore timelines[QUEUE_INDEX_COUNT];
			for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
			{
				families[i] = device_->queue_info.family_indices[i];
				timelines[i] = device_->submitter.queue[i].timeline_semaphore;
			}
			granite_frame_init(&state, &device_->frame_device, frame_index_, device_->num_thread_indices, families, timelines);
		}
		~PerFrame() { granite_frame_deinit(&state); }
		granite_frame state;
	};
	std::vector<std::unique_ptr<PerFrame>> per_frame;
	granite_submitter submitter;
	PerFrame &frame() { return *per_frame[frame_context_index]; }
	unsigned frame_context_index = 0;

	Device()
	{
		granite_submitter_init(&submitter);
		retro_atomic_int_init(&lock.counter, 0);
		lock.drained_ok = retro_eventcount_init(&lock.drained);
		granite_slot_pool_init(&handle_pool.command_buffers, sizeof(granite_cmdbuf), alignof(granite_cmdbuf));
	}
	~Device()
	{
		wait_idle();
		granite_submitter_free(&submitter);
		if (lock.drained_ok)
			retro_eventcount_free(&lock.drained);
		lock.drained_ok = false;
		per_frame.clear();
		granite_slot_pool_clear(&handle_pool.command_buffers);
	}

	Semaphore request_semaphore(VkSemaphoreType type, VkSemaphore vk_semaphore, bool transfer_ownership)
	{
		Semaphore ret = {};
		if (type == VK_SEMAPHORE_TYPE_TIMELINE && !ext.vk12_features.timelineSemaphore)
		{
			LOGE("Timeline semaphores not supported.\n");
			return ret;
		}

		if (vk_semaphore == VK_NULL_HANDLE)
		{
			if (type == VK_SEMAPHORE_TYPE_BINARY)
			{
				vk_semaphore = granite_sync_pool_semaphore(&managers.sync);
			}
			else
			{
				VkSemaphoreTypeCreateInfo type_info = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
				VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
				info.pNext = &type_info;
				type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
				type_info.initialValue = 0;
				if (table->vkCreateSemaphore(device, &info, nullptr, &vk_semaphore) != VK_SUCCESS)
				{
					LOGE("Failed to create semaphore.\n");
					return ret;
				}
			}
			transfer_ownership = true;
		}

		ret.semaphore = vk_semaphore;
		ret.timeline = type == VK_SEMAPHORE_TYPE_TIMELINE;
		ret.owned = transfer_ownership;
		return ret;
	}

	void release_semaphore(Semaphore &semaphore)
	{
		if (semaphore.owned)
		{
			if (semaphore.timeline || semaphore.signalled)
				granite_deferred_list_push(&deferred.lists.semaphores, &semaphore.semaphore);
			else
				granite_deferred_list_push(&deferred.lists.recycled_semaphores, &semaphore.semaphore);
		}
		semaphore = Semaphore{};
	}

	Semaphore request_timeline_semaphore_as_binary(const Semaphore &timeline, uint64_t value)
	{
		Semaphore ret = {};
		ret.semaphore = timeline.semaphore;
		ret.value = value;
		ret.timeline = true;
		return ret;
	}

	void wait_timeline(const Semaphore &timeline, uint64_t value)
	{
		VkSemaphoreWaitInfo wait_info = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		wait_info.pSemaphores = &timeline.semaphore;
		wait_info.semaphoreCount = 1;
		wait_info.pValues = &value;
		table->vkWaitSemaphores(device, &wait_info, UINT64_MAX);
	}

	void add_wait_semaphore_nolock(QueueIndices physical_type, Semaphore semaphore,
	                               VkPipelineStageFlags2 stages, bool flush)
	{
		if (flush)
			granite_submitter_flush(&submitter, &frame().state, physical_type);
		granite_submitter_add_wait(&submitter, physical_type, &semaphore, stages);
		submitter.queue[physical_type].need_fence = 1;
	}

	void submit_and_sync_to_queues(granite_cmdbuf *&cmd, uint32_t sync_to_queues)
	{
		const unsigned physical_type = cmd->type;
		granite_submitter_resolve_cycles(&submitter, &frame().state, physical_type, sync_to_queues);
		submit_nolock(cmd, 0, nullptr);
		granite_submitter_mark_sync(&submitter, physical_type, sync_to_queues);
	}

	void submit_discard_nolock(granite_cmdbuf *&cmd)
	{
		granite_cmdbuf_end(cmd);
		granite_slot_pool_give(&handle_pool.command_buffers, cmd);
		cmd = nullptr;
		decrement_frame_counter_nolock();
	}

	void submit_nolock(granite_cmdbuf *&cmd, unsigned semaphore_count, Semaphore *semaphores)
	{
		const unsigned physical_type = cmd->type;
		granite_cmdbuf_end(cmd);
		granite_frame_push_submission(&frame().state, physical_type, cmd->cmd);
		granite_slot_pool_give(&handle_pool.command_buffers, cmd);
		cmd = nullptr;

		if (semaphore_count)
			granite_submitter_submit(&submitter, &frame().state, physical_type, nullptr, nullptr, semaphore_count,
			                         semaphores);

		decrement_frame_counter_nolock();
	}

	void end_frame_nolock() { granite_submitter_end_frame(&submitter, &frame().state); }
	void flush_frame() { granite_submitter_flush_all(&submitter, &frame().state); }

	granite_cmdbuf *request_command_buffer_nolock(unsigned thread_index, QueueIndices type)
	{
		granite_cmdbuf *state = static_cast<granite_cmdbuf *>(granite_slot_pool_take(&handle_pool.command_buffers));
		if (!state)
		{
			LOGE("No room for a command buffer.\n");
			return nullptr;
		}
		VkCommandBuffer cmd = granite_command_pool_request(&frame().state.cmd_pools[type][thread_index]);

		VkCommandBufferBeginInfo info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		table->vkBeginCommandBuffer(cmd, &info);
		add_frame_counter_nolock();

		granite_cmdbuf_init(state, table, device, cmd, int(type), legacy_pipeline_cache,
		                    (ext.vk13_props.minSubgroupSize << 0) | (ext.vk13_props.maxSubgroupSize << 8),
		                    &s_builder, &s_hooks, s_samplers, &frame_context_index,
		                    consumes_debug_markers());
		state->draw_state.thread_index = thread_index;
		return state;
	}

	void init_frame_contexts(unsigned count)
	{
		wait_drained();
		wait_idle_nolock();

		per_frame.clear();

		frame_device.device = device;
		frame_device.table = table;
		frame_device.sync = &managers.sync;
		frame_device.memory = &managers.memory;
		frame_device.ubo = &managers.ubo;
		frame_device.staging = &managers.staging;
		frame_device.handed_back = &deferred.lists;
		frame_device.timeline = ext.vk12_features.timelineSemaphore;

		for (unsigned i = 0; i < count; i++)
		{
			auto frame = std::unique_ptr<PerFrame>(new PerFrame(this, i));
			per_frame.emplace_back(std::move(frame));
		}
		caches.num_frames = count;
	}

	void wait_idle()
	{
		wait_drained();
		wait_idle_nolock();
	}

	void wait_idle_nolock()
	{
		if (!per_frame.empty())
		{
			granite_frame_drain(&frame().state);
			end_frame_nolock();
		}

		if (device != VK_NULL_HANDLE)
		{
			if (submitter.lock)
				submitter.lock(submitter.lock_user);
			auto result = table->vkDeviceWaitIdle(device);
			if (result != VK_SUCCESS)
				LOGE("vkDeviceWaitIdle failed with code: %d\n", result);
			if (submitter.unlock)
				submitter.unlock(submitter.lock_user);
		}

		granite_buffer_pool_clear(&managers.ubo, nullptr, nullptr);
		granite_buffer_pool_clear(&managers.staging, nullptr, nullptr);
		for (auto &frame : per_frame)
		{
			granite_block_list_clear(&frame->state.ubo_blocks);
			granite_block_list_clear(&frame->state.staging_blocks);
		}

		for (auto &frame : per_frame)
		{
			granite_frame_begin(&frame->state);
			granite_frame_trim(&frame->state);
		}

		granite_device_allocator_garbage_collect(&managers.memory);
	}

	void next_frame_context()
	{
		wait_drained();

		granite_frame_drain(&frame().state);
		end_frame_nolock();

		granite_caches_begin_frame(&caches, frame_context_index);

		frame_context_index++;
		if (frame_context_index >= per_frame.size())
			frame_context_index = 0;

		granite_frame_begin(&frame().state);
	}

	void add_frame_counter_nolock() { retro_atomic_inc_int(&lock.counter); }
	void decrement_frame_counter_nolock()
	{
		if (retro_atomic_fetch_sub_int(&lock.counter, 1) == 1 && lock.drained_ok)
			retro_eventcount_notify(&lock.drained);
	}
	void wait_drained()
	{
		for (;;)
		{
			int key;
			if (retro_atomic_load_acquire_int(&lock.counter) == 0 || !lock.drained_ok)
				return;
			key = retro_eventcount_prepare_wait(&lock.drained);
			if (retro_atomic_load_acquire_int(&lock.counter) == 0)
			{
				retro_eventcount_cancel_wait(&lock.drained);
				return;
			}
			retro_eventcount_commit_wait(&lock.drained, key);
		}
	}
};
}

struct Setup
{
	bool timeline, locked, markers;
	unsigned threads, frames;
	uint32_t families[2], subgroup;
	VkPipelineCache cache;
};

/* one run on either side, through the operations they share */
struct Ops
{
	virtual ~Ops() {}
	virtual granite_cmdbuf *request(unsigned thread, unsigned queue) = 0;
	virtual void submit(granite_cmdbuf *&cmd, unsigned count, granite_semaphore *sems) = 0;
	virtual void discard(granite_cmdbuf *&cmd) = 0;
	virtual void submit_and_sync(granite_cmdbuf *&cmd, uint32_t sync) = 0;
	virtual granite_semaphore request_semaphore(VkSemaphoreType type, VkSemaphore handle, bool owned) = 0;
	virtual void release_semaphore(granite_semaphore &s) = 0;
	virtual granite_semaphore timeline_value(const granite_semaphore &t, uint64_t v) = 0;
	virtual void wait_timeline(const granite_semaphore &t, uint64_t v) = 0;
	virtual void add_wait(unsigned queue, const granite_semaphore &s, VkPipelineStageFlags2 st, bool flush) = 0;
	virtual void flush() = 0;
	virtual void next() = 0;
	virtual void wait_idle() = 0;
	virtual void make(unsigned count) = 0;
	virtual unsigned index() = 0;
	virtual int outstanding() = 0;
	virtual const granite_handed_back *handed() = 0;
	virtual const granite_submitter *submitter() = 0;
};

struct OldOps : Ops
{
	Old::Device d;
	OldOps(const Setup &s)
	{
		d.ext.vk12_features.timelineSemaphore = s.timeline;
		d.ext.vk13_props.minSubgroupSize = s.subgroup & 0xff;
		d.ext.vk13_props.maxSubgroupSize = s.subgroup >> 8;
		d.debug_marker_sensitive = s.markers;
		d.legacy_pipeline_cache = s.cache;
		d.num_thread_indices = s.threads;
		d.queue_info.family_indices[0] = s.families[0];
		d.queue_info.family_indices[1] = s.families[1];
		d.submitter.timeline = s.timeline;
		d.submitter.sync = &s_sync;
		if (s.timeline)
		{
			d.submitter.queue[0].timeline_semaphore = VkSemaphore(0x71);
			d.submitter.queue[1].timeline_semaphore = VkSemaphore(0x72);
		}
		if (s.locked)
		{
			d.submitter.lock = lock_cb;
			d.submitter.unlock = unlock_cb;
			d.submitter.lock_user = reinterpret_cast<void *>(uintptr_t(0x99));
		}
		s_handed[0] = &d.deferred.lists;
		d.init_frame_contexts(s.frames);
	}
	granite_cmdbuf *request(unsigned t, unsigned q) override { return d.request_command_buffer_nolock(t, Old::QueueIndices(q)); }
	void submit(granite_cmdbuf *&c, unsigned n, granite_semaphore *s) override { d.submit_nolock(c, n, s); }
	void discard(granite_cmdbuf *&c) override { d.submit_discard_nolock(c); }
	void submit_and_sync(granite_cmdbuf *&c, uint32_t s) override { d.submit_and_sync_to_queues(c, s); }
	granite_semaphore request_semaphore(VkSemaphoreType t, VkSemaphore h, bool o) override { return d.request_semaphore(t, h, o); }
	void release_semaphore(granite_semaphore &s) override { d.release_semaphore(s); }
	granite_semaphore timeline_value(const granite_semaphore &t, uint64_t v) override { return d.request_timeline_semaphore_as_binary(t, v); }
	void wait_timeline(const granite_semaphore &t, uint64_t v) override { d.wait_timeline(t, v); }
	void add_wait(unsigned q, const granite_semaphore &s, VkPipelineStageFlags2 st, bool f) override
	{
		d.add_wait_semaphore_nolock(Old::QueueIndices(q), s, st, f);
	}
	void flush() override { d.flush_frame(); }
	void next() override { d.next_frame_context(); }
	void wait_idle() override { d.wait_idle(); }
	void make(unsigned n) override { d.init_frame_contexts(n); }
	unsigned index() override { return d.frame_context_index; }
	int outstanding() override { return retro_atomic_load_acquire_int(&d.lock.counter); }
	const granite_handed_back *handed() override { return &d.deferred.lists; }
	const granite_submitter *submitter() override { return &d.submitter; }
};

struct NewOps : Ops
{
	granite_frames f;
	NewOps(const Setup &s)
	{
		granite_frames_init(&f);
		f.memory = &s_memory;
		f.ubo = &s_ubo;
		f.staging = &s_staging;
		f.caches = &s_caches;
		f.builder = &s_builder;
		f.hooks = &s_hooks;
		f.stock_samplers = s_samplers;
		f.submitter.sync = &s_sync;
		f.submitter.timeline = s.timeline;
		if (s.timeline)
		{
			f.submitter.queue[0].timeline_semaphore = VkSemaphore(0x71);
			f.submitter.queue[1].timeline_semaphore = VkSemaphore(0x72);
		}
		if (s.locked)
		{
			f.submitter.lock = lock_cb;
			f.submitter.unlock = unlock_cb;
			f.submitter.lock_user = reinterpret_cast<void *>(uintptr_t(0x99));
		}
		f.subgroup_tag = s.subgroup;
		f.debug_markers = s.markers;
		f.cache = s.cache;
		f.device = DEV;
		f.table = &s_table;
		f.num_threads = s.threads;
		f.families[0] = s.families[0];
		f.families[1] = s.families[1];
		s_handed[1] = &f.handed_back;
		granite_frames_make(&f, s.frames);
	}
	~NewOps() override
	{
		granite_frames_wait_idle(&f);
		granite_frames_free(&f);
	}
	granite_cmdbuf *request(unsigned t, unsigned q) override { return granite_frames_request(&f, t, q); }
	void submit(granite_cmdbuf *&c, unsigned n, granite_semaphore *s) override { granite_frames_submit(&f, &c, n, s); }
	void discard(granite_cmdbuf *&c) override { granite_frames_discard(&f, &c); }
	void submit_and_sync(granite_cmdbuf *&c, uint32_t s) override { granite_frames_submit_and_sync(&f, &c, s); }
	granite_semaphore request_semaphore(VkSemaphoreType t, VkSemaphore h, bool o) override
	{
		return granite_frames_request_semaphore(&f, t, h, o);
	}
	void release_semaphore(granite_semaphore &s) override { granite_frames_release_semaphore(&f, &s); }
	granite_semaphore timeline_value(const granite_semaphore &t, uint64_t v) override { return granite_frames_timeline_value(&t, v); }
	void wait_timeline(const granite_semaphore &t, uint64_t v) override { granite_frames_wait_timeline(&f, &t, v); }
	void add_wait(unsigned q, const granite_semaphore &s, VkPipelineStageFlags2 st, bool fl) override
	{
		granite_frames_add_wait(&f, q, &s, st, fl);
	}
	void flush() override { granite_submitter_flush_all(&f.submitter, granite_frames_current(&f)); }
	void next() override { granite_frames_next(&f); }
	void wait_idle() override { granite_frames_wait_idle(&f); }
	void make(unsigned n) override { granite_frames_make(&f, n); }
	unsigned index() override { return f.index; }
	int outstanding() override { return retro_atomic_load_acquire_int(&f.counter); }
	const granite_handed_back *handed() override { return &f.handed_back; }
	const granite_submitter *submitter() override { return &f.submitter; }
};

static void put_sem(const granite_semaphore &s)
{
	put(60); put(uint64_t(s.semaphore)); put(s.value); put(s.timeline); put(s.signalled); put(s.owned);
}

static std::vector<uint64_t> run(int side, const Setup &setup, uint64_t seed, unsigned steps)
{
	s_log.clear();
	s_handles = 0x1000;
	s_frames_made = 0;
	s_idle_result = VK_SUCCESS;
	s_seed = seed;
	s_handed[0] = s_handed[1] = nullptr;
	{
		Ops *ops = side == 0 ? static_cast<Ops *>(new OldOps(setup)) : static_cast<Ops *>(new NewOps(setup));
		std::vector<granite_cmdbuf *> held;
		std::vector<granite_semaphore> sems;
		unsigned frames = setup.frames;
		for (unsigned i = 0; i < steps; i++)
		{
			const unsigned op = rnd() % 15;
			put(70); put(op);
			s_idle_result = rnd() % 13 == 0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
			switch (op)
			{
			case 0: case 1: case 2:
				if (frames)
				{
					held.push_back(ops->request(rnd() % setup.threads, setup.timeline || rnd() % 2 ? rnd() % 2 : 0));
					if (held.back())
						put(held.back()->draw_state.thread_index);
				}
				break;
			case 3: case 4:
				if (!held.empty())
				{
					const size_t k = rnd() % held.size();
					granite_semaphore out[3] = {};
					const unsigned n = rnd() % 3 == 0 ? 1 + rnd() % 3 : 0;
					ops->submit(held[k], n, out);
					put(uint64_t(uintptr_t(held[k])));
					for (unsigned j = 0; j < n; j++)
					{
						put_sem(out[j]);
						sems.push_back(out[j]);
					}
					held.erase(held.begin() + k);
				}
				break;
			case 5:
				if (!held.empty())
				{
					const size_t k = rnd() % held.size();
					ops->discard(held[k]);
					put(uint64_t(uintptr_t(held[k])));
					held.erase(held.begin() + k);
				}
				break;
			case 6:
				if (!held.empty())
				{
					const size_t k = rnd() % held.size();
					ops->submit_and_sync(held[k], rnd() % 4);
					put(uint64_t(uintptr_t(held[k])));
					held.erase(held.begin() + k);
				}
				break;
			case 7:
			{
				const VkSemaphoreType t = rnd() % 2 ? VK_SEMAPHORE_TYPE_TIMELINE : VK_SEMAPHORE_TYPE_BINARY;
				const VkSemaphore h = rnd() % 3 == 0 ? VkSemaphore(++s_handles) : VK_NULL_HANDLE;
				granite_semaphore s = ops->request_semaphore(t, h, rnd() % 2 != 0);
				put_sem(s);
				if (rnd() % 2)
					s.signalled = 1;
				sems.push_back(s);
				break;
			}
			case 8:
				if (!sems.empty())
				{
					const size_t k = rnd() % sems.size();
					ops->release_semaphore(sems[k]);
					put_sem(sems[k]);
					sems.erase(sems.begin() + k);
				}
				break;
			case 9:
				for (const granite_semaphore &s : sems)
					if (s.timeline && !s.value)
					{
						const uint64_t v = 1 + rnd() % 100;
						put_sem(ops->timeline_value(s, v));
						ops->wait_timeline(s, v);
						break;
					}
				break;
			case 10:
				if (!sems.empty() && frames)
				{
					const size_t k = rnd() % sems.size();
					ops->add_wait(rnd() % 2, sems[k], VkPipelineStageFlags2(1ull << (rnd() % 40)), rnd() % 2 != 0);
				}
				break;
			case 11:
				if (frames)
					ops->flush();
				break;
			case 12: case 13: case 14:
				/* (single-threaded: the frame moves on with nothing outstanding) */
				while (!held.empty())
				{
					ops->submit(held.back(), 0, nullptr);
					held.pop_back();
				}
				if (op == 12 && frames)
					ops->next();
				else if (op == 13)
					ops->wait_idle();
				else
				{
					/* (no fewer than the index needs: the old code read past
					 * its frames there) */
					frames = ops->index() + 1 + rnd() % (3 - ops->index());
					ops->make(frames);
				}
				break;
			}
			put(80); put(ops->index()); put(uint64_t(ops->outstanding())); put(held.size());
			put(ops->submitter()->queue[0].need_fence); put(ops->submitter()->queue[1].need_fence);
		}
		while (!held.empty())
		{
			ops->submit(held.back(), 0, nullptr);
			held.pop_back();
		}
		delete ops;
	}
	put(90); put(s_caches.num_frames);
	return s_log;
}

int main(int argc, char **argv)
{
	unsigned runs = argc > 1 ? unsigned(atoi(argv[1])) : 2000;
	unsigned failures = 0;
	size_t values = 0;
	s_table.vkBeginCommandBuffer = f_begin;
	s_table.vkDeviceWaitIdle = f_wait_idle;
	s_table.vkCreateSemaphore = f_create_semaphore;
	s_table.vkWaitSemaphores = f_wait_semaphores;
	for (unsigned r = 0; r < runs; r++)
	{
		s_seed = 0x9e3779b97f4a7c15ull ^ r;
		Setup s;
		s.timeline = r & 1;
		s.locked = (r & 2) != 0;
		s.markers = (r & 4) != 0;
		s.threads = 1 + rnd() % 4;
		s.frames = 1 + rnd() % 3;
		s.families[0] = rnd() % 4;
		s.families[1] = rnd() % 4;
		s.subgroup = (4u << (rnd() % 4)) | ((32u << (rnd() % 2)) << 8);
		s.cache = rnd() % 2 ? VkPipelineCache(0x5150) : VK_NULL_HANDLE;
		const uint64_t seed = rnd();
		const unsigned steps = 1 + rnd() % 120;
		s_caches.num_frames = 0;
		const std::vector<uint64_t> a = run(0, s, seed, steps);
		s_caches.num_frames = 0;
		const std::vector<uint64_t> b = run(1, s, seed, steps);
		values += a.size();
		if (a != b)
		{
			size_t at = 0;
			while (at < a.size() && at < b.size() && a[at] == b[at])
				at++;
			printf("run %u: differs at %zu of %zu/%zu (%llu vs %llu)\n", r, at, a.size(), b.size(),
			       at < a.size() ? (unsigned long long)a[at] : 0ull, at < b.size() ? (unsigned long long)b[at] : 0ull);
			if (getenv("DUMP"))
				for (size_t k = at > 40 ? at - 40 : 0; k < at + 6 && k < a.size(); k++)
					printf("  %zu: %llu %llu\n", k, (unsigned long long)a[k], (unsigned long long)b[k]);
			if (++failures > 5)
				break;
		}
	}
	if (failures)
	{
		printf("granitedeviceframes: FAILED\n");
		return 1;
	}
	printf("granitedeviceframes: %u runs, %zu logged values, the same: ok\n", runs, values);
	return 0;
}
