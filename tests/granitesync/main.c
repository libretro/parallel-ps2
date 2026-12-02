/* Granite's C pools on Vulkan entry points that count what they make and
 * destroy.
 *
 * The unsignalled fences and binary semaphores (sync_pool.c):
 *   - one asked for with none kept is created; one handed back is handed
 *     out again, the last first, with nothing created;
 *   - up to GRANITE_SYNC_POOL_ROOM of each are kept, and one handed back
 *     past that is destroyed: the pool never grows;
 *   - VK_NULL_HANDLE handed back is ignored, and a failed create hands out
 *     VK_NULL_HANDLE;
 *   - deinit destroys exactly what is kept, and nothing for a pool never
 *     set up; every object made is destroyed once by the end.
 *
 * A thread's command buffers (cmd_pool.c):
 *   - none without a queue family; begin resets the pool only after
 *     buffers were handed out, and they are handed out again in order
 *     with nothing allocated;
 *   - past the room a buffer is allocated, used once and not kept, said
 *     once; a failed allocation hands out VK_NULL_HANDLE, not kept;
 *   - trim gives everything back; deinit frees what is kept and the pool.
 * C89. */
#include <stdio.h>
#include <string.h>

#include "sync_pool.h"
#include "cmd_pool.h"

#define OBJECTS 256

static unsigned s_made, s_destroyed, s_fail;
static int s_alive[OBJECTS + 1];
static int failures;

static unsigned s_logged;

void pgs_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
	s_logged++;
}

static VkResult make(uint64_t *out)
{
	if (s_fail || s_made >= OBJECTS)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	s_made++;
	s_alive[s_made] = 1;
	*out = s_made;
	return VK_SUCCESS;
}

static void destroy(uint64_t h)
{
	if (h == 0 || h > OBJECTS || !s_alive[h])
	{
		printf("  FAIL: destroyed %u, which is not alive\n", (unsigned)h);
		failures++;
		return;
	}
	s_alive[h] = 0;
	s_destroyed++;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice d, const VkFenceCreateInfo *info,
                                                   const VkAllocationCallbacks *a, VkFence *out)
{
	uint64_t h = 0;
	VkResult r;
	(void)d; (void)a;
	if (info->sType != VK_STRUCTURE_TYPE_FENCE_CREATE_INFO || info->flags)
	{
		printf("  FAIL: a fence asked for signalled or of another kind\n");
		failures++;
	}
	r = make(&h);
	if (r == VK_SUCCESS)
		*out = (VkFence)(uintptr_t)h;
	return r;
}

static VKAPI_ATTR void VKAPI_CALL destroy_fence(VkDevice d, VkFence f, const VkAllocationCallbacks *a)
{
	(void)d; (void)a;
	destroy((uint64_t)(uintptr_t)f);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_semaphore(VkDevice d, const VkSemaphoreCreateInfo *info,
                                                       const VkAllocationCallbacks *a, VkSemaphore *out)
{
	uint64_t h = 0;
	VkResult r;
	(void)d; (void)a;
	if (info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO || info->pNext)
	{
		printf("  FAIL: a semaphore asked for that is not plain binary\n");
		failures++;
	}
	r = make(&h);
	if (r == VK_SUCCESS)
		*out = (VkSemaphore)(uintptr_t)h;
	return r;
}

static VKAPI_ATTR void VKAPI_CALL destroy_semaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a)
{
	(void)d; (void)a;
	destroy((uint64_t)(uintptr_t)s);
}



#define CHECK(cond, what) \
	do { if (!(cond)) { printf("  FAIL: %s\n", what); failures++; } } while (0)

/* The command pool's entry points: one pool, its buffers numbered. */
static unsigned s_pools_made, s_pools_destroyed, s_bufs_made, s_bufs_freed, s_resets, s_release_resets,
	s_trims, s_alloc_fail;

static VKAPI_ATTR VkResult VKAPI_CALL create_command_pool(VkDevice d, const VkCommandPoolCreateInfo *info,
                                                          const VkAllocationCallbacks *a, VkCommandPool *out)
{
	(void)d; (void)a;
	if (info->sType != VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO ||
	    info->flags != VK_COMMAND_POOL_CREATE_TRANSIENT_BIT || info->queueFamilyIndex != 7)
	{
		printf("  FAIL: a command pool asked for of another kind\n");
		failures++;
	}
	s_pools_made++;
	*out = (VkCommandPool)(uintptr_t)0x1000;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_command_pool(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a)
{
	(void)d; (void)a; (void)p;
	s_pools_destroyed++;
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_command_buffers(VkDevice d, const VkCommandBufferAllocateInfo *info,
                                                               VkCommandBuffer *out)
{
	(void)d;
	if (info->commandBufferCount != 1 || info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY)
	{
		printf("  FAIL: command buffers asked for of another kind\n");
		failures++;
	}
	if (s_alloc_fail)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*out = (VkCommandBuffer)(uintptr_t)(0x10000 + ++s_bufs_made);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL free_command_buffers(VkDevice d, VkCommandPool p, uint32_t n,
                                                       const VkCommandBuffer *bufs)
{
	(void)d; (void)p; (void)bufs;
	s_bufs_freed += n;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_command_pool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f)
{
	(void)d; (void)p;
	if (f & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)
		s_release_resets++;
	else
		s_resets++;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL trim_command_pool(VkDevice d, VkCommandPool p, VkCommandPoolTrimFlags f)
{
	(void)d; (void)p; (void)f;
	s_trims++;
}

static granite_command_pool s_cmd, s_cmd_none, s_cmd_never;

static void command_pool_cases(void)
{
	VkCommandBuffer first[3], b;
	unsigned i, logged;

	granite_command_pool_deinit(&s_cmd_never);
	granite_command_pool_init(&s_cmd_none, (VkDevice)0, VK_QUEUE_FAMILY_IGNORED, create_command_pool,
	                          destroy_command_pool, allocate_command_buffers, free_command_buffers,
	                          reset_command_pool, trim_command_pool);
	CHECK(granite_command_pool_request(&s_cmd_none) == VK_NULL_HANDLE, "no buffers without a queue family");
	granite_command_pool_begin(&s_cmd_none);
	granite_command_pool_trim(&s_cmd_none);
	granite_command_pool_deinit(&s_cmd_none);
	CHECK(s_pools_made == 0 && s_resets + s_release_resets + s_trims + s_bufs_made == 0,
	      "a pool without a queue family calls nothing");

	granite_command_pool_init(&s_cmd, (VkDevice)0, 7, create_command_pool, destroy_command_pool,
	                          allocate_command_buffers, free_command_buffers, reset_command_pool,
	                          trim_command_pool);
	CHECK(s_pools_made == 1, "one VkCommandPool for a queue family");
	granite_command_pool_begin(&s_cmd);
	CHECK(s_resets == 0, "begin with nothing handed out resets nothing");
	for (i = 0; i < 3; i++)
		first[i] = granite_command_pool_request(&s_cmd);
	CHECK(s_bufs_made == 3, "three buffers asked for with none kept are three allocated");
	granite_command_pool_begin(&s_cmd);
	CHECK(s_resets == 1, "begin after buffers were handed out resets the pool");
	for (i = 0; i < 3; i++)
		CHECK(granite_command_pool_request(&s_cmd) == first[i], "buffers handed out again in order");
	CHECK(s_bufs_made == 3, "handed out again with nothing allocated");

	/* A busy frame: past the room. */
	granite_command_pool_begin(&s_cmd);
	logged = s_logged;
	for (i = 0; i < GRANITE_COMMAND_POOL_ROOM + 2; i++)
		b = granite_command_pool_request(&s_cmd);
	CHECK(b != VK_NULL_HANDLE && s_cmd.count == GRANITE_COMMAND_POOL_ROOM &&
	      s_bufs_made == GRANITE_COMMAND_POOL_ROOM + 2, "past the room buffers are allocated and not kept");
	CHECK(s_logged == logged + 1, "going past the room is said once");
	granite_command_pool_begin(&s_cmd);
	CHECK(granite_command_pool_request(&s_cmd) == first[0], "the kept ones come round again");

	s_alloc_fail = 1;
	granite_command_pool_begin(&s_cmd);
	for (i = 0; i < GRANITE_COMMAND_POOL_ROOM; i++)
		granite_command_pool_request(&s_cmd);
	CHECK(granite_command_pool_request(&s_cmd) == VK_NULL_HANDLE && s_cmd.count == GRANITE_COMMAND_POOL_ROOM,
	      "a failed allocation hands out VK_NULL_HANDLE");
	s_alloc_fail = 0;

	granite_command_pool_trim(&s_cmd);
	CHECK(s_release_resets == 1 && s_trims == 1 && s_bufs_freed == GRANITE_COMMAND_POOL_ROOM && s_cmd.count == 0,
	      "trim frees every buffer kept and trims the pool");
	b = granite_command_pool_request(&s_cmd);
	CHECK(s_bufs_made == GRANITE_COMMAND_POOL_ROOM + 3, "after trim a buffer is allocated anew");
	(void)b;
	granite_command_pool_deinit(&s_cmd);
	CHECK(s_bufs_freed == GRANITE_COMMAND_POOL_ROOM + 1 && s_pools_destroyed == 1,
	      "deinit frees what is kept and the pool");
	granite_command_pool_deinit(&s_cmd);
	CHECK(s_pools_destroyed == 1, "a second deinit destroys nothing");
}

static granite_sync_pool s_pool, s_never;

int main(void)
{
	VkSemaphore sem[3], again;
	VkFence fences[GRANITE_SYNC_POOL_ROOM + 6];
	unsigned i, made;

	/* A pool never set up, zeroed as the device's is, lets go of nothing. */
	granite_sync_pool_deinit(&s_never);

	granite_sync_pool_init(&s_pool, (VkDevice)0, create_fence, destroy_fence, create_semaphore,
	                       destroy_semaphore);

	for (i = 0; i < 3; i++)
		sem[i] = granite_sync_pool_semaphore(&s_pool);
	CHECK(s_made == 3 && sem[0] != sem[1] && sem[1] != sem[2] && sem[0] != sem[2] && sem[2] != VK_NULL_HANDLE,
	      "three semaphores asked for with none kept are three made");
	for (i = 0; i < 3; i++)
		granite_sync_pool_recycle_semaphore(&s_pool, sem[i]);
	granite_sync_pool_recycle_semaphore(&s_pool, VK_NULL_HANDLE);
	CHECK(s_pool.semaphore_count == 3, "VK_NULL_HANDLE handed back is kept");
	again = granite_sync_pool_semaphore(&s_pool);
	CHECK(again == sem[2] && s_made == 3, "a semaphore handed back is handed out again, the last first");
	granite_sync_pool_recycle_semaphore(&s_pool, again);

	made = s_made;
	for (i = 0; i < GRANITE_SYNC_POOL_ROOM + 6; i++)
		fences[i] = granite_sync_pool_fence(&s_pool);
	CHECK(s_made == made + GRANITE_SYNC_POOL_ROOM + 6, "fences asked for with none kept are made");
	for (i = 0; i < GRANITE_SYNC_POOL_ROOM + 6; i++)
		granite_sync_pool_recycle_fence(&s_pool, fences[i]);
	CHECK(s_pool.fence_count == GRANITE_SYNC_POOL_ROOM && s_destroyed == 6,
	      "fences handed back past the room are destroyed, the rest kept");
	granite_sync_pool_recycle_fence(&s_pool, VK_NULL_HANDLE);
	CHECK(s_pool.fence_count == GRANITE_SYNC_POOL_ROOM && s_destroyed == 6, "VK_NULL_HANDLE fence ignored");
	made = s_made;
	for (i = 0; i < GRANITE_SYNC_POOL_ROOM; i++)
		fences[i] = granite_sync_pool_fence(&s_pool);
	CHECK(s_made == made && s_pool.fence_count == 0, "the kept fences are handed out with none made");
	s_fail = 1;
	CHECK(granite_sync_pool_fence(&s_pool) == VK_NULL_HANDLE, "a fence that cannot be made is VK_NULL_HANDLE");
	CHECK(granite_sync_pool_semaphore(&s_pool) != VK_NULL_HANDLE, "a kept semaphore needs no create");
	s_fail = 0;
	for (i = 0; i < GRANITE_SYNC_POOL_ROOM; i++)
		granite_sync_pool_recycle_fence(&s_pool, fences[i]);

	granite_sync_pool_deinit(&s_pool);
	CHECK(s_pool.fence_count == 0 && s_pool.semaphore_count == 0, "deinit keeps nothing");
	/* One semaphore was handed out above and not back: the caller's. */
	CHECK(s_destroyed + 1 == s_made, "deinit destroys exactly what is kept");
	granite_sync_pool_deinit(&s_pool);
	CHECK(s_destroyed + 1 == s_made, "a second deinit destroys nothing");

	command_pool_cases();

	if (failures)
	{
		printf("granitesync: FAILED (%d)\n", failures);
		return 1;
	}
	printf("granitesync: ok, %u made\n", s_made);
	return 0;
}
