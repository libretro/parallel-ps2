// frame.c against Device::PerFrame and Device::Deferred it replaces (Old
// below, from git): random runs of objects handed back (framebuffers,
// views, images, buffers, descriptor pools, semaphores to destroy or to
// reuse), drained into a frame, fences and the waits' semaphores pushed,
// timeline values set, frames waited on (in time or not) and begun again,
// pools trimmed, and the frames torn down; with and without timeline
// semaphores. The device's table, its command pools, sync pool, memory
// and upload block lists are this test's sinks; deferred_list.c and
// slot_pool.c are the real ones. Every call made, in order, with its
// arguments must match.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "frame.h"
#include "VKLoader.h"

static std::vector<uint64_t> s_log;
static void put(uint64_t v) { s_log.push_back(v); }
static uint64_t s_seed;
static uint32_t answer()
{
	s_seed = s_seed * 6364136223846793005ull + 1442695040888963407ull;
	return uint32_t(s_seed >> 33);
}

/* the table */
static void VKAPI_CALL f_destroy_framebuffer(VkDevice, VkFramebuffer x, const VkAllocationCallbacks *) { put(1); put(uint64_t(x)); }
static void VKAPI_CALL f_destroy_image_view(VkDevice, VkImageView x, const VkAllocationCallbacks *) { put(2); put(uint64_t(x)); }
static void VKAPI_CALL f_destroy_buffer_view(VkDevice, VkBufferView x, const VkAllocationCallbacks *) { put(3); put(uint64_t(x)); }
static void VKAPI_CALL f_destroy_semaphore(VkDevice, VkSemaphore x, const VkAllocationCallbacks *) { put(4); put(uint64_t(x)); }
static void VKAPI_CALL f_destroy_descriptor_pool(VkDevice, VkDescriptorPool x, const VkAllocationCallbacks *) { put(5); put(uint64_t(x)); }
static VkResult VKAPI_CALL f_wait_semaphores(VkDevice, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
	put(6); put(info->sType); put(info->flags); put(info->semaphoreCount); put(timeout);
	for (uint32_t i = 0; i < info->semaphoreCount; i++) { put(uint64_t(info->pSemaphores[i])); put(info->pValues[i]); }
	return timeout != UINT64_MAX && answer() % 3 == 0 ? VK_TIMEOUT : VK_SUCCESS;
}
static VkResult VKAPI_CALL f_wait_fences(VkDevice, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout)
{
	put(7); put(n); put(all); put(timeout);
	for (uint32_t i = 0; i < n; i++) put(uint64_t(f[i]));
	return timeout != UINT64_MAX && answer() % 3 == 0 ? VK_TIMEOUT : VK_SUCCESS;
}
static VkResult VKAPI_CALL f_reset_fences(VkDevice, uint32_t n, const VkFence *f)
{
	put(8); put(n);
	for (uint32_t i = 0; i < n; i++) put(uint64_t(f[i]));
	return VK_SUCCESS;
}

/* the device's other parts */
extern "C" {
void granite_command_pool_init(granite_command_pool *p, VkDevice, uint32_t family, PFN_vkCreateCommandPool,
                               PFN_vkDestroyCommandPool, PFN_vkAllocateCommandBuffers, PFN_vkFreeCommandBuffers,
                               PFN_vkResetCommandPool, PFN_vkTrimCommandPool)
{
	put(20); put(family);
	(void)p;
}
static uint64_t pool_id(const granite_command_pool *p);
void granite_command_pool_deinit(granite_command_pool *p) { put(21); put(pool_id(p)); }
void granite_command_pool_begin(granite_command_pool *p) { put(22); put(pool_id(p)); }
void granite_command_pool_trim(granite_command_pool *p) { put(23); put(pool_id(p)); }
void granite_sync_pool_recycle_fence(granite_sync_pool *, VkFence f) { put(24); put(uint64_t(f)); }
void granite_sync_pool_recycle_semaphore(granite_sync_pool *, VkSemaphore s) { put(25); put(uint64_t(s)); }
void granite_device_allocator_destroy_image(granite_device_allocator *, granite_retired_image *r)
{
	put(26); put(uint64_t(r->image)); put(uint64_t(uintptr_t(r->alloc.memory)));
}
void granite_device_allocator_destroy_buffer(granite_device_allocator *, granite_retired_buffer *r)
{
	put(27); put(uint64_t(r->buffer)); put(uint64_t(uintptr_t(r->alloc.memory)));
}
int granite_block_list_init(granite_block_list *list, size_t capacity)
{
	put(28); put(capacity);
	memset(list, 0, sizeof(*list));
	return 1;
}
void granite_block_list_recycle(granite_block_list *, granite_buffer_pool *pool) { put(29); put(uint64_t(uintptr_t(pool) & 0xff)); }
void granite_block_list_free(granite_block_list *) { put(30); }
}

/* (a command pool by its place: queue * 64 + thread) */
static const granite_command_pool *s_pools_base[2][GRANITE_QUEUE_COUNT];
static unsigned s_threads;
static uint64_t pool_id(const granite_command_pool *p)
{
	for (int f = 0; f < 2; f++)
		for (int q = 0; q < GRANITE_QUEUE_COUNT; q++)
			if (s_pools_base[f][q] && p >= s_pools_base[f][q] && p < s_pools_base[f][q] + s_threads)
				return uint64_t(f * 1000 + q * 64 + (p - s_pools_base[f][q]));
	return ~0ull;
}

namespace Old
{
/* Device::Deferred, PerFrame and drain/take/retire as they were */
struct Deferred
{
	granite_deferred_list destroyed_framebuffers, destroyed_image_views, destroyed_buffer_views, destroyed_images,
		destroyed_buffers, destroyed_descriptor_pools, recycled_semaphores, destroyed_semaphores;
	Deferred()
	{
		granite_deferred_list_init(&destroyed_framebuffers, sizeof(VkFramebuffer), alignof(VkFramebuffer));
		granite_deferred_list_init(&destroyed_image_views, sizeof(VkImageView), alignof(VkImageView));
		granite_deferred_list_init(&destroyed_buffer_views, sizeof(VkBufferView), alignof(VkBufferView));
		granite_deferred_list_init(&destroyed_images, sizeof(granite_retired_image), alignof(granite_retired_image));
		granite_deferred_list_init(&destroyed_buffers, sizeof(granite_retired_buffer), alignof(granite_retired_buffer));
		granite_deferred_list_init(&destroyed_descriptor_pools, sizeof(VkDescriptorPool), alignof(VkDescriptorPool));
		granite_deferred_list_init(&recycled_semaphores, sizeof(VkSemaphore), alignof(VkSemaphore));
		granite_deferred_list_init(&destroyed_semaphores, sizeof(VkSemaphore), alignof(VkSemaphore));
	}
	~Deferred()
	{
		granite_deferred_list_free(&destroyed_framebuffers);
		granite_deferred_list_free(&destroyed_image_views);
		granite_deferred_list_free(&destroyed_buffer_views);
		granite_deferred_list_free(&destroyed_images);
		granite_deferred_list_free(&destroyed_buffers);
		granite_deferred_list_free(&destroyed_descriptor_pools);
		granite_deferred_list_free(&recycled_semaphores);
		granite_deferred_list_free(&destroyed_semaphores);
	}
};

struct Device;
struct PerFrame
{
	struct Retired
	{
		granite_deferred_node *head = nullptr;
		granite_deferred_node **tail = &head;
	};
	PerFrame(Device *device_, unsigned frame_index_);
	~PerFrame();
	bool wait(uint64_t timeout);
	void begin();
	void trim_command_pools();

	Device &device;
	unsigned frame_index;
	const VulkanDeviceTable &table;
	granite_command_pool *cmd_pools[GRANITE_QUEUE_COUNT] = {};
	unsigned num_cmd_pools = 0;
	VkSemaphore timeline_semaphores[GRANITE_QUEUE_COUNT] = {};
	uint64_t timeline_fences[GRANITE_QUEUE_COUNT] = {};
	granite_block_list ubo_blocks = {}, staging_blocks = {};
	std::vector<VkFence> wait_and_recycle_fences;
	Retired destroyed_framebuffers, destroyed_image_views, destroyed_buffer_views, destroyed_images, destroyed_buffers,
		destroyed_descriptor_pools;
	std::vector<VkSemaphore> recycled_semaphores;
	Retired handed_back_semaphores, destroyed_semaphores;
};

struct Device
{
	VulkanDeviceTable *table;
	VkDevice device;
	bool timeline;
	unsigned num_thread_indices;
	uint32_t family_indices[GRANITE_QUEUE_COUNT];
	VkSemaphore timeline_semaphores[GRANITE_QUEUE_COUNT];
	granite_sync_pool *sync;
	granite_device_allocator *memory;
	granite_buffer_pool *ubo, *staging;
	Deferred deferred;

	static void take_deferred(granite_deferred_list &list, PerFrame::Retired &retired)
	{
		granite_deferred_node *n = granite_deferred_list_take(&list);
		if (!n)
			return;
		*retired.tail = n;
		while (n->next)
			n = n->next;
		retired.tail = &n->next;
	}
	template <typename T, typename F>
	static void retire_deferred(granite_deferred_list &list, PerFrame::Retired &retired, F &&func)
	{
		granite_deferred_node *n = retired.head;
		while (n)
		{
			granite_deferred_node *next = n->next;
			func(*static_cast<T *>(granite_deferred_list_value(&list, n)));
			granite_deferred_list_release(&list, n);
			n = next;
		}
		retired.head = nullptr;
		retired.tail = &retired.head;
	}
	void drain_deferred(PerFrame &f)
	{
		take_deferred(deferred.destroyed_framebuffers, f.destroyed_framebuffers);
		take_deferred(deferred.destroyed_image_views, f.destroyed_image_views);
		take_deferred(deferred.destroyed_buffer_views, f.destroyed_buffer_views);
		take_deferred(deferred.destroyed_images, f.destroyed_images);
		take_deferred(deferred.destroyed_buffers, f.destroyed_buffers);
		take_deferred(deferred.destroyed_descriptor_pools, f.destroyed_descriptor_pools);
		take_deferred(deferred.recycled_semaphores, f.handed_back_semaphores);
		take_deferred(deferred.destroyed_semaphores, f.destroyed_semaphores);
	}
};

PerFrame::PerFrame(Device *device_, unsigned frame_index_)
    : device(*device_), frame_index(frame_index_), table(*device_->table)
{
	const unsigned count = device_->num_thread_indices;
	num_cmd_pools = count;
	for (int i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		timeline_semaphores[i] = device.timeline_semaphores[i];
		cmd_pools[i] = static_cast<granite_command_pool *>(calloc(count, sizeof(granite_command_pool)));
		s_pools_base[frame_index_][i] = cmd_pools[i];
		for (unsigned j = 0; j < count; j++)
			granite_command_pool_init(&cmd_pools[i][j], device_->device, device_->family_indices[i],
			                          table.vkCreateCommandPool, table.vkDestroyCommandPool,
			                          table.vkAllocateCommandBuffers, table.vkFreeCommandBuffers,
			                          table.vkResetCommandPool, table.vkTrimCommandPool);
	}
	granite_block_list_init(&ubo_blocks, 64) && granite_block_list_init(&staging_blocks, 256);
	wait_and_recycle_fences.reserve(64);
	recycled_semaphores.reserve(64);
}

bool PerFrame::wait(uint64_t timeout)
{
	VkDevice vkdevice = device.device;
	bool has_timeline = true;
	for (auto &sem : timeline_semaphores)
		if (sem == VK_NULL_HANDLE)
		{
			has_timeline = false;
			break;
		}
	if (device.timeline && has_timeline)
	{
		VkSemaphoreWaitInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		VkSemaphore sems[GRANITE_QUEUE_COUNT];
		uint64_t values[GRANITE_QUEUE_COUNT];
		for (int i = 0; i < GRANITE_QUEUE_COUNT; i++)
		{
			if (timeline_fences[i])
			{
				sems[info.semaphoreCount] = timeline_semaphores[i];
				values[info.semaphoreCount] = timeline_fences[i];
				info.semaphoreCount++;
			}
		}
		if (info.semaphoreCount)
		{
			info.pSemaphores = sems;
			info.pValues = values;
			if (table.vkWaitSemaphores(vkdevice, &info, timeout) != VK_SUCCESS)
				return false;
		}
	}
	if (!wait_and_recycle_fences.empty())
	{
		if (table.vkWaitForFences(vkdevice, wait_and_recycle_fences.size(), wait_and_recycle_fences.data(), VK_TRUE, timeout) != VK_SUCCESS)
			return false;
		table.vkResetFences(vkdevice, wait_and_recycle_fences.size(), wait_and_recycle_fences.data());
		for (auto &fence : wait_and_recycle_fences)
			granite_sync_pool_recycle_fence(device.sync, fence);
		wait_and_recycle_fences.clear();
	}
	return true;
}

void PerFrame::begin()
{
	VkDevice vkdevice = device.device;
	wait(UINT64_MAX);
	for (int i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (cmd_pools[i])
			for (unsigned j = 0; j < num_cmd_pools; j++)
				granite_command_pool_begin(&cmd_pools[i][j]);
	granite_block_list_recycle(&ubo_blocks, device.ubo);
	granite_block_list_recycle(&staging_blocks, device.staging);
	Deferred &d = device.deferred;
	Device::retire_deferred<VkFramebuffer>(d.destroyed_framebuffers, destroyed_framebuffers,
	                [&](VkFramebuffer framebuffer) { table.vkDestroyFramebuffer(vkdevice, framebuffer, nullptr); });
	Device::retire_deferred<VkImageView>(d.destroyed_image_views, destroyed_image_views,
	                [&](VkImageView view) { table.vkDestroyImageView(vkdevice, view, nullptr); });
	Device::retire_deferred<VkBufferView>(d.destroyed_buffer_views, destroyed_buffer_views,
	                [&](VkBufferView view) { table.vkDestroyBufferView(vkdevice, view, nullptr); });
	Device::retire_deferred<granite_retired_image>(d.destroyed_images, destroyed_images, [&](granite_retired_image &image) {
		granite_device_allocator_destroy_image(device.memory, &image);
	});
	Device::retire_deferred<granite_retired_buffer>(d.destroyed_buffers, destroyed_buffers, [&](granite_retired_buffer &buffer) {
		granite_device_allocator_destroy_buffer(device.memory, &buffer);
	});
	Device::retire_deferred<VkSemaphore>(d.destroyed_semaphores, destroyed_semaphores,
	                [&](VkSemaphore semaphore) { table.vkDestroySemaphore(vkdevice, semaphore, nullptr); });
	Device::retire_deferred<VkDescriptorPool>(d.destroyed_descriptor_pools, destroyed_descriptor_pools,
	                [&](VkDescriptorPool pool) { table.vkDestroyDescriptorPool(vkdevice, pool, nullptr); });
	for (auto &semaphore : recycled_semaphores)
		granite_sync_pool_recycle_semaphore(device.sync, semaphore);
	recycled_semaphores.clear();
	Device::retire_deferred<VkSemaphore>(d.recycled_semaphores, handed_back_semaphores,
	                [&](VkSemaphore semaphore) { granite_sync_pool_recycle_semaphore(device.sync, semaphore); });
}

void PerFrame::trim_command_pools()
{
	for (int i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (cmd_pools[i])
			for (unsigned j = 0; j < num_cmd_pools; j++)
				granite_command_pool_trim(&cmd_pools[i][j]);
}

PerFrame::~PerFrame()
{
	device.drain_deferred(*this);
	begin();
	granite_block_list_free(&ubo_blocks);
	granite_block_list_free(&staging_blocks);
	for (int i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		if (!cmd_pools[i])
			continue;
		for (unsigned j = 0; j < num_cmd_pools; j++)
			granite_command_pool_deinit(&cmd_pools[i][j]);
		free(cmd_pools[i]);
	}
}
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 3000;
	VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkDestroyFramebuffer = f_destroy_framebuffer;
	table.vkDestroyImageView = f_destroy_image_view;
	table.vkDestroyBufferView = f_destroy_buffer_view;
	table.vkDestroySemaphore = f_destroy_semaphore;
	table.vkDestroyDescriptorPool = f_destroy_descriptor_pool;
	table.vkWaitSemaphores = f_wait_semaphores;
	table.vkWaitForFences = f_wait_fences;
	table.vkResetFences = f_reset_fences;
	granite_sync_pool sync;
	granite_device_allocator memory;
	granite_buffer_pool pools[2];
	size_t calls = 0;

	for (int run = 0; run < runs && !fails; run++)
	{
		const uint64_t seed = rng;
		const bool timeline = rnd(2);
		const unsigned threads = 1 + unsigned(rnd(4));
		s_threads = threads;
		const int steps = 1 + int(rnd(200));
		const uint32_t families[GRANITE_QUEUE_COUNT] = { uint32_t(rnd(4)), uint32_t(rnd(4)) };
		VkSemaphore timelines[GRANITE_QUEUE_COUNT];
		for (int q = 0; q < GRANITE_QUEUE_COUNT; q++)
			timelines[q] = rnd(5) ? VkSemaphore(uintptr_t(0x500 + q)) : VK_NULL_HANDLE;
		const uint64_t answers = rng;
		std::vector<uint64_t> logs[2];
		uint64_t after = 0;

		for (int side = 0; side < 2; side++)
		{
			rng = seed;
			for (int k = 0; k < 6; k++) rnd(2); /* (the setup's draws) */
			s_seed = answers;
			s_log.clear();
			memset(s_pools_base, 0, sizeof(s_pools_base));
			uint64_t next_handle = 0x10000;
			if (!side)
			{
				Old::Device d;
				d.table = &table;
				d.device = VkDevice(uintptr_t(0x77));
				d.timeline = timeline;
				d.num_thread_indices = threads;
				memcpy(d.family_indices, families, sizeof(families));
				memcpy(d.timeline_semaphores, timelines, sizeof(timelines));
				d.sync = &sync;
				d.memory = &memory;
				d.ubo = &pools[0];
				d.staging = &pools[1];
				{
					Old::PerFrame *frames[2] = { new Old::PerFrame(&d, 0), new Old::PerFrame(&d, 1) };
					unsigned cur = 0;
					for (int step = 0; step < steps; step++)
					{
						const unsigned op = unsigned(rnd(12));
						Old::PerFrame &f = *frames[cur];
						const uint64_t h = next_handle++;
						switch (op)
						{
						case 0: { VkFramebuffer x = VkFramebuffer(h); granite_deferred_list_push(&d.deferred.destroyed_framebuffers, &x); break; }
						case 1: { VkImageView x = VkImageView(h); granite_deferred_list_push(&d.deferred.destroyed_image_views, &x); break; }
						case 2: { VkBufferView x = VkBufferView(h); granite_deferred_list_push(&d.deferred.destroyed_buffer_views, &x); break; }
						case 3: { granite_retired_image x = {}; x.image = VkImage(h); x.alloc.memory = (decltype(x.alloc.memory))(uintptr_t)(h * 3); granite_deferred_list_push(&d.deferred.destroyed_images, &x); break; }
						case 4: { granite_retired_buffer x = {}; x.buffer = VkBuffer(h); x.alloc.memory = (decltype(x.alloc.memory))(uintptr_t)(h * 5); granite_deferred_list_push(&d.deferred.destroyed_buffers, &x); break; }
						case 5: { VkDescriptorPool x = VkDescriptorPool(h); granite_deferred_list_push(&d.deferred.destroyed_descriptor_pools, &x); break; }
						case 6: { VkSemaphore x = VkSemaphore(h); granite_deferred_list_push(rnd(2) ? &d.deferred.recycled_semaphores : &d.deferred.destroyed_semaphores, &x); break; }
						case 7: d.drain_deferred(f); break;
						case 8:
							if (rnd(2)) f.wait_and_recycle_fences.push_back(VkFence(h));
							else f.recycled_semaphores.push_back(VkSemaphore(h));
							f.timeline_fences[rnd(GRANITE_QUEUE_COUNT)] = rnd(3) ? h : 0;
							break;
						case 9: put(f.wait(rnd(2) ? 0 : 1000)); break;
						case 10:
							/* the frame advances: drained, the next begun */
							d.drain_deferred(f);
							cur ^= 1;
							frames[cur]->begin();
							break;
						default: if (rnd(4) == 0) f.trim_command_pools(); break;
						}
					}
					delete frames[0];
					delete frames[1];
				}
			}
			else
			{
				granite_handed_back hb;
				granite_handed_back_init(&hb);
				granite_frame_device dev;
				dev.device = VkDevice(uintptr_t(0x77));
				dev.table = &table;
				dev.sync = &sync;
				dev.memory = &memory;
				dev.ubo = &pools[0];
				dev.staging = &pools[1];
				dev.handed_back = &hb;
				dev.timeline = timeline;
				granite_frame frames[2];
				for (unsigned i = 0; i < 2; i++)
				{
					granite_frame_init(&frames[i], &dev, i, threads, families, timelines);
					for (int q = 0; q < GRANITE_QUEUE_COUNT; q++)
						s_pools_base[i][q] = frames[i].cmd_pools[q];
				}
				unsigned cur = 0;
				for (int step = 0; step < steps; step++)
				{
					const unsigned op = unsigned(rnd(12));
					granite_frame &f = frames[cur];
					const uint64_t h = next_handle++;
					switch (op)
					{
					case 0: { VkFramebuffer x = VkFramebuffer(h); granite_deferred_list_push(&hb.framebuffers, &x); break; }
					case 1: { VkImageView x = VkImageView(h); granite_deferred_list_push(&hb.image_views, &x); break; }
					case 2: { VkBufferView x = VkBufferView(h); granite_deferred_list_push(&hb.buffer_views, &x); break; }
					case 3: { granite_retired_image x = {}; x.image = VkImage(h); x.alloc.memory = (decltype(x.alloc.memory))(uintptr_t)(h * 3); granite_deferred_list_push(&hb.images, &x); break; }
					case 4: { granite_retired_buffer x = {}; x.buffer = VkBuffer(h); x.alloc.memory = (decltype(x.alloc.memory))(uintptr_t)(h * 5); granite_deferred_list_push(&hb.buffers, &x); break; }
					case 5: { VkDescriptorPool x = VkDescriptorPool(h); granite_deferred_list_push(&hb.descriptor_pools, &x); break; }
					case 6: { VkSemaphore x = VkSemaphore(h); granite_deferred_list_push(rnd(2) ? &hb.recycled_semaphores : &hb.semaphores, &x); break; }
					case 7: granite_frame_drain(&f); break;
					case 8:
						if (rnd(2)) granite_frame_push_fence(&f, VkFence(h));
						else granite_frame_push_recycled_semaphore(&f, VkSemaphore(h));
						f.timeline_fences[rnd(GRANITE_QUEUE_COUNT)] = rnd(3) ? h : 0;
						break;
					case 9: put(uint64_t(granite_frame_wait(&f, rnd(2) ? 0 : 1000) != 0)); break;
					case 10:
						granite_frame_drain(&f);
						cur ^= 1;
						granite_frame_begin(&frames[cur]);
						break;
					default: if (rnd(4) == 0) granite_frame_trim(&f); break;
					}
				}
				granite_frame_deinit(&frames[0]);
				granite_frame_deinit(&frames[1]);
				granite_handed_back_free(&hb);
			}
			logs[side] = s_log;
			if (!side)
				after = rng;
			else
				CHECK(rng == after, "run %d: the two drew differently", run);
		}
		size_t at = 0;
		while (at < logs[0].size() && at < logs[1].size() && logs[0][at] == logs[1][at])
			at++;
		CHECK(logs[0].size() == logs[1].size() && at == logs[0].size(),
		      "run %d: the logs differ at %zu (%zu against %zu): old %llx, C %llx", run, at, logs[0].size(),
		      logs[1].size(), (unsigned long long)(at < logs[0].size() ? logs[0][at] : 0),
		      (unsigned long long)(at < logs[1].size() ? logs[1][at] : 0));
		calls += logs[0].size();
	}
	if (fails)
	{
		printf("graniteframe: FAILED\n");
		return 1;
	}
	printf("graniteframe: %d runs as before (%zu logged words of calls and arguments, the same)\n", runs, calls);
	return 0;
}
