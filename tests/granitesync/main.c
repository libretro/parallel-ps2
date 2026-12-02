/* Granite's pool of unsignalled fences and binary semaphores (sync_pool.c),
 * on Vulkan entry points that count what they make and destroy:
 *   - one asked for with none kept is created; one handed back is handed
 *     out again, the last first, with nothing created;
 *   - up to GRANITE_SYNC_POOL_ROOM of each are kept, and one handed back
 *     past that is destroyed: the pool never grows;
 *   - VK_NULL_HANDLE handed back is ignored, and a failed create hands out
 *     VK_NULL_HANDLE;
 *   - deinit destroys exactly what is kept, and nothing for a pool never
 *     set up; every object made is destroyed once by the end.
 * C89. */
#include <stdio.h>
#include <string.h>

#include "sync_pool.h"

#define OBJECTS 256

static unsigned s_made, s_destroyed, s_fail;
static int s_alive[OBJECTS + 1];
static int failures;

void pgs_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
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

	if (failures)
	{
		printf("granitesync: FAILED (%d)\n", failures);
		return 1;
	}
	printf("granitesync: ok, %u made\n", s_made);
	return 0;
}
