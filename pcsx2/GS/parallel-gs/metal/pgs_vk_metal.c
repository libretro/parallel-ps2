/* SPDX-License-Identifier: LGPL-3.0+ */

/* The Vulkan calls paraLLEl-GS makes, on a Metal device (pgs_vk_metal.h).
 * MSVC C89. */

#if defined(ENABLE_METAL) && defined(HAVE_PARALLEL_GS)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include "pgs_vk_metal.h"
#include "pgs_spv_air.h"
#include "../Granite/util/logging.h"

/* Of libdispatch. Its header has this only where the compiler has blocks.
 * Without a destructor the data is copied. */
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

/* A block, as the compiler that has them lays one out: a function and what
 * it takes with it. This one is called when a command buffer is done, and
 * Metal copies it. */
extern void *_NSConcreteStackBlock[32];
typedef struct pgsm_done_block
{
	void *isa;
	int flags, reserved;
	void (*call)(struct pgsm_done_block *self, id commands);
	const struct pgsm_block_size { unsigned long reserved, size; } *size;
	struct pgsm_device *device;
	int serial;
} pgsm_done_block;

/* ---- capacity: fixed when the device is opened ---- */
#define PGSM_MAX_BINDINGS       32          /* a set's, each of an array's textures one */
#define PGSM_MAX_SETS           4
#define PGSM_MAX_PUSH_BYTES     256
#define PGSM_ROW_BUFFERS        31          /* Metal's places for a stage's buffers */
#define PGSM_ROW_TEXTURES       31
#define PGSM_ROW_SAMPLERS       16
#define PGSM_MAX_BEHIND         256         /* command buffers under way, and values of a semaphore */
#define PGSM_CACHE_NEW          8192        /* shaders a session adds to the pipeline cache */
#define PGSM_CACHE_MAX_BYTES    (128u << 20) /* past this the cache starts over */

enum { PGSM_MEMORY_DEVICE = 0, PGSM_MEMORY_HOST = 1, PGSM_MEMORY_IMAGES = 2, PGSM_MEMORY_TYPES = 3 };

/* From Metal's headers */
typedef unsigned long pgsm_uint;            /* NSUInteger */
typedef struct { pgsm_uint width, height, depth; } pgsm_size;
typedef struct { pgsm_uint x, y, z; } pgsm_origin;
typedef struct { pgsm_uint x, y, width, height; } pgsm_rect;
typedef struct { pgsm_uint location, length; } pgsm_range;
typedef struct { double red, green, blue, alpha; } pgsm_color;
typedef struct { double x, y, width, height, znear, zfar; } pgsm_viewport;

#define PGSM_STORAGE_SHARED     0u
#define PGSM_STORAGE_PRIVATE    2u
#define PGSM_OPTIONS(storage)   ((pgsm_uint)(storage) << 4)
#define PGSM_USAGE_READ         1u
#define PGSM_USAGE_WRITE        2u
#define PGSM_USAGE_TARGET       4u
#define PGSM_TEXTURE_2D         2u
#define PGSM_TEXTURE_2D_ARRAY   3u
#define PGSM_LOAD_NOT           0u
#define PGSM_LOAD               1u
#define PGSM_LOAD_CLEAR         2u
#define PGSM_STORE_NOT          0u
#define PGSM_STORE              1u
#define PGSM_TRIANGLES          3u
#define PGSM_STRIP              4u
#define PGSM_STATUS_ERROR       5u
#define PGSM_CONCURRENT         1u
#define PGSM_SCOPE_ALL          3u          /* buffers and textures */
#define PGSM_FAMILY_APPLE7      1007L       /* A14, M1 */
#define PGSM_SIMD_LANES         32u         /* those GPUs' */

/* ---- messages, by what they take and return ---- */

/* objc_msgSend() goes on to the method with the arguments as they are: it
 * has to be called as what the method is, never as what it is declared. */
static void (*pgsm_message)(void) = (void (*)(void))objc_msgSend;
#define PGSM_SEND(ret, params) ((ret (*) params)pgsm_message)
#define PGSM_SEL(name) sel_registerName(name)

static id pgsm_send(id object, const char *name) { return PGSM_SEND(id, (id, SEL))(object, PGSM_SEL(name)); }
static id pgsm_send_id(id object, const char *name, id v) { return PGSM_SEND(id, (id, SEL, id))(object, PGSM_SEL(name), v); }
static id pgsm_send_uint(id object, const char *name, pgsm_uint v)
{
	return PGSM_SEND(id, (id, SEL, pgsm_uint))(object, PGSM_SEL(name), v);
}
static void pgsm_set_uint(id object, const char *name, pgsm_uint v)
{
	PGSM_SEND(void, (id, SEL, pgsm_uint))(object, PGSM_SEL(name), v);
}
static void pgsm_set_bool(id object, const char *name, int v)
{
	PGSM_SEND(void, (id, SEL, BOOL))(object, PGSM_SEL(name), v ? 1 : 0);
}
static void pgsm_set_id(id object, const char *name, id v)
{
	PGSM_SEND(void, (id, SEL, id))(object, PGSM_SEL(name), v);
}
static uint64_t pgsm_get_64(id object, const char *name)
{
	return PGSM_SEND(uint64_t, (id, SEL))(object, PGSM_SEL(name));
}
static int pgsm_responds(id object, const char *name)
{
	return object && PGSM_SEND(BOOL, (id, SEL, SEL))(object, PGSM_SEL("respondsToSelector:"), PGSM_SEL(name)) != 0;
}
/* the caller's to release */
static id pgsm_make(const char *name) { return pgsm_send((id)objc_getClass(name), "new"); }
static id pgsm_retain(id object) { return object ? pgsm_send(object, "retain") : NULL; }
static void pgsm_release(id object)
{
	if (object)
		pgsm_send(object, "release");
}
/* What Metal hands out without a reference goes with this. */
static id pgsm_pool_new(void) { return pgsm_make("NSAutoreleasePool"); }
static void pgsm_pool_drain(id pool) { pgsm_send(pool, "drain"); }

/* ---- the objects ---- */

typedef struct pgsm_device pgsm_device;

typedef struct pgsm_memory
{
	id buffer;              /* NULL: images' */
	uint8_t *mapped;
	VkDeviceSize size;
} pgsm_memory;

typedef struct pgsm_buffer
{
	id buffer;              /* its memory's */
	VkDeviceSize offset, size;
} pgsm_buffer;

typedef struct pgsm_buffer_view
{
	const pgsm_buffer *buffer;
	VkFormat format;
	VkDeviceSize offset;
} pgsm_buffer_view;

typedef struct pgsm_image
{
	id texture;
	VkFormat format;
	uint32_t width, height, layers, levels;
} pgsm_image;

typedef struct pgsm_image_view
{
	pgsm_image *image;
	id texture;             /* as a shader has it: the image's own, or a view of it */
	uint32_t base_level, base_layer;
	int is_array;
} pgsm_image_view;

/* (one colour attachment) */
typedef struct pgsm_render_pass
{
	VkFormat format;
	uint8_t load, store;
} pgsm_render_pass;

typedef struct pgsm_framebuffer
{
	pgsm_image_view *view;
	uint32_t width, height;
} pgsm_framebuffer;

typedef struct pgsm_set_layout
{
	struct { uint8_t type, there; id immutable; } bindings[PGSM_MAX_BINDINGS]; /* an array is that many bindings */
} pgsm_set_layout;

typedef struct pgsm_shader_module
{
	uint32_t *words;
	unsigned count;
	uint64_t key;           /* of the words */
} pgsm_shader_module;

/* What a stage of a pipeline takes: spvg_air_info, and of a texel buffer
 * the format its shader was made for. */
typedef struct pgsm_stage
{
	spvg_air_info info;
	VkFormat texel_formats[SPVG_AIR_MAX_PLACES];
} pgsm_stage;

typedef struct pgsm_pipeline
{
	id state;
	int compute;
	pgsm_stage stages[2];    /* a vertex and a fragment shader; or a kernel, the first */
	unsigned n_stages;
	pgsm_uint primitive, cull, winding;
} pgsm_pipeline;

typedef struct pgsm_slot
{
	id buffer, texture, sampler;
	VkDeviceSize offset;
	VkFormat format;        /* a texel buffer's */
	int is_array;           /* a texture of layers */
} pgsm_slot;

typedef struct pgsm_set
{
	pgsm_set_layout layout;  /* (the one it was made with may be gone: a copy) */
	pgsm_slot slots[PGSM_MAX_BINDINGS];
} pgsm_set;

typedef struct pgsm_pool
{
	pgsm_set *sets;
	unsigned max_sets, n_sets;
} pgsm_pool;

typedef struct pgsm_template
{
	VkDescriptorUpdateTemplateEntry entries[PGSM_MAX_BINDINGS];
	unsigned count;
} pgsm_template;

/* what an encoder has at a stage's places */
typedef struct pgsm_row
{
	id buffers[PGSM_ROW_BUFFERS], textures[PGSM_ROW_TEXTURES], samplers[PGSM_ROW_SAMPLERS];
	VkDeviceSize offsets[PGSM_ROW_BUFFERS];
} pgsm_row;

enum { PGSM_NO_ENCODER = 0, PGSM_BLIT, PGSM_COMPUTE, PGSM_RENDER };

typedef struct pgsm_command_pool
{
	struct pgsm_command_buffer *buffers; /* all it made */
} pgsm_command_pool;

typedef struct pgsm_command_buffer
{
	pgsm_device *dev;
	struct pgsm_command_buffer *next;
	id commands;            /* the MTLCommandBuffer, from where it begins until it is submitted */
	id encoder;
	int encoding;           /* PGSM_*: what the encoder is for */
	int free;               /* freed: the pool's to hand out again */
	/* what is bound, for graphics [0] and for compute [1] */
	struct
	{
		const pgsm_pipeline *pipeline;
		const pgsm_set *sets[PGSM_MAX_SETS];
		int sets_dirty, push_dirty;
	} bound[2];
	/* and what the encoder has of it */
	const pgsm_pipeline *has_pipeline;
	pgsm_row rows[2];        /* the vertex and the fragment shader's; or the kernel's, the first */
	int has_view;           /* the viewport, the scissor and the blend colour as they are */
	uint8_t push[PGSM_MAX_PUSH_BYTES];
	pgsm_viewport viewport;
	VkRect2D scissor;
	float blend[4];
	uint32_t target_width, target_height;
} pgsm_command_buffer;

/* What is waited for is the command buffer that was the newest when it was
 * asked for, by its number (pgsm_device's .done). 0: nothing. */
typedef struct pgsm_fence
{
	int serial, pending, signaled;
} pgsm_fence;

/* A timeline semaphore: the numbers of the command buffers that bring it
 * to its last PGSM_MAX_BEHIND values. One thread submits, any reads. */
typedef struct pgsm_semaphore
{
	retro_atomic_int_t serials[PGSM_MAX_BEHIND];
	retro_atomic_int_t value;       /* the newest there is a command buffer for */
	uint64_t initial;
} pgsm_semaphore;

struct pgsm_device
{
	id dev, queue;
	int unified, ready;
	pgsm_uint most_bytes;    /* a buffer's */
	VkDeviceSize memory;
	char name[64];
	/* Command buffers are numbered as they are submitted. Metal says when
	 * one is done, on a thread of its own, which puts its number in .done
	 * and wakes who waits. */
	retro_atomic_int_t submitted, done[PGSM_MAX_BEHIND];
	retro_eventcount_t ended;
	id last;                /* the newest */
	struct pgsm_block_size block_size;
	id blank[2];            /* a texture, and one of layers: where a shader could read one of the two and has the other */
	/* for the tests: calls given what is not done here, shaders translated,
	 * pipelines made, shaders out of the pipeline cache */
	retro_atomic_int_t counts[4];
	/* the messages of every draw and dispatch: the vertex shader's, the
	 * fragment shader's, the kernel's */
	struct
	{
		SEL buffer[3], offset[3], texture[3], sampler[3], bytes[3];
		SEL compute_state, dispatch, dispatch_indirect, barrier;
		SEL render_state, viewport, scissor, blend, cull, winding, draw, draw_instances;
	} sel;
};

#define PGSM_PTR(type, handle) ((type*)(uintptr_t)(handle))
#define PGSM_HANDLE(type, pointer) ((type)(uintptr_t)(pointer))

static pgsm_device *pgsm_dev;

static void pgsm_refuse(pgsm_device *d, const char *what)
{
	retro_atomic_fetch_add_int(&d->counts[0], 1);
	pgs_log(3, "Metal: %s.\n", what);
}

/* what Metal says of an NSError */
static void pgsm_refuse_why(pgsm_device *d, const char *what, id error)
{
	const id text = error ? pgsm_send(error, "localizedDescription") : NULL;
	const char *why = text ? PGSM_SEND(const char*, (id, SEL))(text, PGSM_SEL("UTF8String")) : NULL;
	pgsm_refuse(d, what);
	pgs_log(3, "Metal:    %s\n", why ? why : "no reason given");
}

void pgsm_counts(unsigned counts[4])
{
	unsigned i;
	for (i = 0; i < 4; i++)
		counts[i] = pgsm_dev ? (unsigned)retro_atomic_load_acquire_int(&pgsm_dev->counts[i]) : 0;
}

/* ---- memory ---- */

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu,
		VkPhysicalDeviceMemoryProperties *props)
{
	const pgsm_device *d = PGSM_PTR(pgsm_device, gpu);
	memset(props, 0, sizeof(*props));
	props->memoryTypeCount = PGSM_MEMORY_TYPES;
	props->memoryTypes[PGSM_MEMORY_DEVICE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	props->memoryTypes[PGSM_MEMORY_HOST].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
		| VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	props->memoryTypes[PGSM_MEMORY_IMAGES].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	/* (one memory: the CPU's buffer is the GPU's) */
	if (d->unified)
		props->memoryTypes[PGSM_MEMORY_HOST].propertyFlags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	else
		props->memoryTypes[PGSM_MEMORY_HOST].heapIndex = 1;
	props->memoryHeapCount = d->unified ? 1 : 2;
	props->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
	props->memoryHeaps[0].size = d->memory;
	props->memoryHeaps[1].size = d->unified ? 0 : d->memory;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_FreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *alloc)
{
	pgsm_memory *m = PGSM_PTR(pgsm_memory, memory);
	(void)device;
	(void)alloc;
	if (!m)
		return;
	pgsm_release(m->buffer);
	free(m);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
		const VkAllocationCallbacks *alloc, VkDeviceMemory *memory)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	pgsm_memory *m;
	(void)alloc;
	if (info->memoryTypeIndex >= PGSM_MEMORY_TYPES)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	m = (pgsm_memory*)calloc(1, sizeof(*m));
	if (!m)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	m->size = info->allocationSize;
	if (info->memoryTypeIndex != PGSM_MEMORY_IMAGES)
	{
		const int host = info->memoryTypeIndex == PGSM_MEMORY_HOST;
		m->buffer = PGSM_SEND(id, (id, SEL, pgsm_uint, pgsm_uint))(d->dev, PGSM_SEL("newBufferWithLength:options:"),
				(pgsm_uint)m->size, PGSM_OPTIONS(host ? PGSM_STORAGE_SHARED : PGSM_STORAGE_PRIVATE));
		if (!m->buffer)
		{
			free(m);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
		if (host)
			m->mapped = PGSM_SEND(uint8_t*, (id, SEL))(m->buffer, PGSM_SEL("contents"));
	}
	*memory = PGSM_HANDLE(VkDeviceMemory, m);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_MapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
		VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
	pgsm_memory *m = PGSM_PTR(pgsm_memory, memory);
	(void)device;
	(void)size;
	(void)flags;
	if (!m->mapped)
		return VK_ERROR_MEMORY_MAP_FAILED;
	*data = m->mapped + offset;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_UnmapMemory(VkDevice device, VkDeviceMemory memory)
{
	/* (mapped for as long as it lives) */
	(void)device;
	(void)memory;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_FlushMappedMemoryRanges(VkDevice device, uint32_t count,
		const VkMappedMemoryRange *ranges)
{
	(void)device;
	(void)count;
	(void)ranges;
	return VK_SUCCESS;
}

/* ---- buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkBuffer *buffer)
{
	pgsm_buffer *b = (pgsm_buffer*)calloc(1, sizeof(*b));
	(void)device;
	(void)alloc;
	if (!b)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	b->size = info->size;
	*buffer = PGSM_HANDLE(VkBuffer, b);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_buffer, buffer));
}

static void pgsm_no_dedicated(void *chain)
{
	VkBaseOutStructure *next;
	for (next = (VkBaseOutStructure*)chain; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
		{
			((VkMemoryDedicatedRequirements*)next)->prefersDedicatedAllocation = VK_FALSE;
			((VkMemoryDedicatedRequirements*)next)->requiresDedicatedAllocation = VK_FALSE;
		}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetBufferMemoryRequirements2(VkDevice device,
		const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
	const pgsm_buffer *b = PGSM_PTR(pgsm_buffer, info->buffer);
	(void)device;
	/* (a uniform buffer is bound at a multiple of 256) */
	req->memoryRequirements.size = (b->size + 255) & ~(VkDeviceSize)255;
	req->memoryRequirements.alignment = 256;
	req->memoryRequirements.memoryTypeBits = (1u << PGSM_MEMORY_DEVICE) | (1u << PGSM_MEMORY_HOST);
	pgsm_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_BindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
		VkDeviceSize offset)
{
	pgsm_buffer *b = PGSM_PTR(pgsm_buffer, buffer);
	const pgsm_memory *m = PGSM_PTR(pgsm_memory, memory);
	if (!m->buffer || (offset & 255) || offset + b->size > m->size)
	{
		pgsm_refuse(PGSM_PTR(pgsm_device, device), "a buffer could not be placed in its memory");
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	b->buffer = m->buffer;
	b->offset = offset;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateBufferView(VkDevice device, const VkBufferViewCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkBufferView *view)
{
	pgsm_buffer_view *v;
	(void)alloc;
	(void)device;
	v = (pgsm_buffer_view*)calloc(1, sizeof(*v));
	if (!v)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	v->buffer = PGSM_PTR(pgsm_buffer, info->buffer);
	v->format = info->format;
	v->offset = info->offset;
	*view = PGSM_HANDLE(VkBufferView, v);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyBufferView(VkDevice device, VkBufferView view, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_buffer_view, view));
}

/* ---- images ---- */

/* A Vulkan format as Metal has it (0: not known), and a texel's bytes:
 * those the renderer's images are of. */
static pgsm_uint pgsm_format(VkFormat format, unsigned *bytes)
{
	pgsm_uint f;
	unsigned n = 4;
	switch (format)
	{
		case VK_FORMAT_R8G8B8A8_UNORM: f = 70; break;
		case VK_FORMAT_R32G32_UINT:    f = 103; n = 8; break;
		case VK_FORMAT_R16G16_SFLOAT:  f = 65; break;
		case VK_FORMAT_R32_SFLOAT:     f = 55; break;
		case VK_FORMAT_R8_UNORM:       f = 10; n = 1; break;
		default:                       f = 0; n = 0; break;
	}
	if (bytes)
		*bytes = n;
	return f;
}

/* (the caller's to release; NULL: refused) */
static id pgsm_texture(pgsm_device *d, pgsm_uint format, int is_array, uint32_t width, uint32_t height, uint32_t layers,
		uint32_t levels, pgsm_uint usage)
{
	const id desc = pgsm_make("MTLTextureDescriptor");
	id texture;
	pgsm_set_uint(desc, "setTextureType:", is_array ? PGSM_TEXTURE_2D_ARRAY : PGSM_TEXTURE_2D);
	pgsm_set_uint(desc, "setPixelFormat:", format);
	pgsm_set_uint(desc, "setWidth:", width);
	pgsm_set_uint(desc, "setHeight:", height);
	pgsm_set_uint(desc, "setMipmapLevelCount:", levels);
	if (is_array)
		pgsm_set_uint(desc, "setArrayLength:", layers);
	pgsm_set_uint(desc, "setStorageMode:", PGSM_STORAGE_PRIVATE);
	pgsm_set_uint(desc, "setUsage:", usage);
	texture = pgsm_send_id(d->dev, "newTextureWithDescriptor:", desc);
	pgsm_release(desc);
	return texture;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateImage(VkDevice device, const VkImageCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkImage *image)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	const pgsm_uint format = pgsm_format(info->format, NULL);
	pgsm_uint usage = 0;
	pgsm_image *i;
	(void)alloc;
	if (!format || info->imageType != VK_IMAGE_TYPE_2D || info->samples != VK_SAMPLE_COUNT_1_BIT)
	{
		pgsm_refuse(d, "an image of a kind not known here");
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	i = (pgsm_image*)calloc(1, sizeof(*i));
	if (!i)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	i->format = info->format;
	i->width = info->extent.width;
	i->height = info->extent.height;
	i->layers = info->arrayLayers;
	i->levels = info->mipLevels;
	if (info->usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT
				| VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
		usage |= PGSM_USAGE_READ;
	if (info->usage & VK_IMAGE_USAGE_STORAGE_BIT)
		usage |= PGSM_USAGE_WRITE;
	if (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
		usage |= PGSM_USAGE_TARGET;
	i->texture = pgsm_texture(d, format, i->layers > 1, i->width, i->height, i->layers, i->levels, usage);
	if (!i->texture)
	{
		pgsm_refuse(d, "the device refused an image");
		free(i);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*image = PGSM_HANDLE(VkImage, i);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *alloc)
{
	pgsm_image *i = PGSM_PTR(pgsm_image, image);
	(void)device;
	(void)alloc;
	if (!i)
		return;
	pgsm_release(i->texture);
	free(i);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements *req)
{
	const pgsm_image *i = PGSM_PTR(pgsm_image, image);
	VkDeviceSize size = 0;
	unsigned bytes, level;
	(void)device;
	pgsm_format(i->format, &bytes);
	for (level = 0; level < i->levels; level++)
		size += (VkDeviceSize)(i->width >> level ? i->width >> level : 1u) * (i->height >> level ? i->height >> level : 1u);
	/* (the texture is an allocation of its own: this is a place in a block
	 * that holds nothing, of the texture's size, as the renderer counts what
	 * its textures take) */
	req->size = (size * bytes * i->layers + 4095) & ~(VkDeviceSize)4095;
	req->alignment = 4096;
	req->memoryTypeBits = 1u << PGSM_MEMORY_IMAGES;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetImageMemoryRequirements2(VkDevice device, const VkImageMemoryRequirementsInfo2 *info,
		VkMemoryRequirements2 *req)
{
	pgsm_GetImageMemoryRequirements(device, info->image, &req->memoryRequirements);
	pgsm_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
	(void)device;
	(void)image;
	(void)memory;
	(void)offset;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkImageView *view)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	pgsm_image *image = PGSM_PTR(pgsm_image, info->image);
	pgsm_image_view *v = (pgsm_image_view*)calloc(1, sizeof(*v));
	const int is_array = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	const pgsm_uint format = pgsm_format(info->format, NULL);
	pgsm_range levels, layers;
	(void)alloc;
	if (!v)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	if (!format || (info->viewType != VK_IMAGE_VIEW_TYPE_2D && !is_array))
	{
		pgsm_refuse(d, "an image view of a kind not known here");
		free(v);
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	levels.location = info->subresourceRange.baseMipLevel;
	levels.length = info->subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS
		? image->levels - levels.location : info->subresourceRange.levelCount;
	layers.location = info->subresourceRange.baseArrayLayer;
	layers.length = info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS
		? image->layers - layers.location : info->subresourceRange.layerCount;
	v->image = image;
	v->base_level = (uint32_t)levels.location;
	v->base_layer = (uint32_t)layers.location;
	v->is_array = is_array;
	if (info->format == image->format && is_array == (image->layers > 1) && levels.length == image->levels
			&& layers.length == image->layers)
		v->texture = pgsm_retain(image->texture);
	else
		v->texture = PGSM_SEND(id, (id, SEL, pgsm_uint, pgsm_uint, pgsm_range, pgsm_range))(image->texture,
				PGSM_SEL("newTextureViewWithPixelFormat:textureType:levels:slices:"), format,
				is_array ? PGSM_TEXTURE_2D_ARRAY : PGSM_TEXTURE_2D, levels, layers);
	if (!v->texture)
	{
		pgsm_refuse(d, "the device refused an image view");
		free(v);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*view = PGSM_HANDLE(VkImageView, v);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks *alloc)
{
	pgsm_image_view *v = PGSM_PTR(pgsm_image_view, view);
	(void)device;
	(void)alloc;
	if (!v)
		return;
	pgsm_release(v->texture);
	free(v);
}

static pgsm_uint pgsm_address(VkSamplerAddressMode mode)
{
	switch (mode)
	{
		case VK_SAMPLER_ADDRESS_MODE_REPEAT:          return 2;
		case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return 3;
		case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER: return 4; /* (to nothing: every border here is) */
		default: break;
	}
	return 0;
}

/* (a VkSampler is the MTLSamplerState) */
static id pgsm_sampler(pgsm_device *d, const VkSamplerCreateInfo *info)
{
	const id desc = pgsm_make("MTLSamplerDescriptor");
	id s;
	pgsm_set_uint(desc, "setMinFilter:", info->minFilter == VK_FILTER_LINEAR);
	pgsm_set_uint(desc, "setMagFilter:", info->magFilter == VK_FILTER_LINEAR);
	pgsm_set_uint(desc, "setMipFilter:", info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? 2 : 1);
	pgsm_set_uint(desc, "setSAddressMode:", pgsm_address(info->addressModeU));
	pgsm_set_uint(desc, "setTAddressMode:", pgsm_address(info->addressModeV));
	s = pgsm_send_id(d->dev, "newSamplerStateWithDescriptor:", desc);
	pgsm_release(desc);
	return s;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateSampler(VkDevice device, const VkSamplerCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkSampler *sampler)
{
	const id s = pgsm_sampler(PGSM_PTR(pgsm_device, device), info);
	(void)alloc;
	if (!s)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*sampler = PGSM_HANDLE(VkSampler, s);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroySampler(VkDevice device, VkSampler sampler, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	pgsm_release((id)(uintptr_t)sampler);
}

/* ---- keys: what names a shader in the pipeline cache ---- */

static uint64_t pgsm_key_word(uint64_t key, uint32_t word)
{
	key = (key ^ word) * (((uint64_t)0x9e3779b9u << 32) | 0x7f4a7c15u);
	return key ^ (key >> 29);
}

static uint64_t pgsm_key_words(const uint32_t *words, size_t count)
{
	uint64_t key = ((uint64_t)0xcbf29ce4u << 32) | 0x84222325u;
	size_t i;
	for (i = 0; i < count; i++)
		key = pgsm_key_word(key, words[i]);
	return key;
}

/* ---- shader modules, layouts ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkShaderModule *module)
{
	pgsm_shader_module *s = (pgsm_shader_module*)malloc(sizeof(*s) + info->codeSize);
	(void)device;
	(void)alloc;
	if (!s)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	s->words = (uint32_t*)(s + 1);
	s->count = (unsigned)(info->codeSize / 4);
	memcpy(s->words, info->pCode, info->codeSize);
	s->key = pgsm_key_words(s->words, s->count);
	*module = PGSM_HANDLE(VkShaderModule, s);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyShaderModule(VkDevice device, VkShaderModule module, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_shader_module, module));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateDescriptorSetLayout(VkDevice device,
		const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *layout)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	pgsm_set_layout *l = (pgsm_set_layout*)calloc(1, sizeof(*l));
	unsigned i, k;
	(void)alloc;
	if (!l)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	for (i = 0; i < info->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding *from = &info->pBindings[i];
		if (!from->descriptorCount)
			continue;
		if (from->binding + from->descriptorCount > PGSM_MAX_BINDINGS)
		{
			pgsm_refuse(d, "a descriptor set layout with more than a set has here");
			free(l);
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}
		for (k = 0; k < from->descriptorCount; k++)
		{
			if (l->bindings[from->binding + k].there)
			{
				pgsm_refuse(d, "a descriptor set layout with a binding behind an array");
				free(l);
				return VK_ERROR_OUT_OF_HOST_MEMORY;
			}
			l->bindings[from->binding + k].type = (uint8_t)from->descriptorType;
			l->bindings[from->binding + k].there = 1;
			if (from->pImmutableSamplers)
				l->bindings[from->binding + k].immutable = (id)(uintptr_t)from->pImmutableSamplers[k];
		}
	}
	*layout = PGSM_HANDLE(VkDescriptorSetLayout, l);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
		const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_set_layout, layout));
}

/* (a pipeline's shaders say what they take: its layout adds nothing) */
static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkPipelineLayout *layout)
{
	uint32_t i;
	int fits = info->setLayoutCount <= PGSM_MAX_SETS;
	(void)alloc;
	for (i = 0; i < info->pushConstantRangeCount; i++)
		if (info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size > PGSM_MAX_PUSH_BYTES)
			fits = 0;
	if (!fits)
	{
		pgsm_refuse(PGSM_PTR(pgsm_device, device), "a pipeline layout of more sets or push constants than there are here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*layout = PGSM_HANDLE(VkPipelineLayout, 1);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyPipelineLayout(VkDevice device, VkPipelineLayout layout,
		const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)layout;
	(void)alloc;
}

/* ---- the pipeline cache ----
 *
 * Its data, which the caller keeps in a file, is
 *
 *    the header (24 bytes: magic, version, the translator's stamp, the
 *       system it is for, the number of shaders, spvg_air_info's size)
 *    the index, sorted by key (key, where, size: 16 bytes each)
 *    the shaders, each its spvg_air_info and its library
 *
 * A shader's key is its SPIR-V, stage and specialization constants.
 *
 * Threads: pipelines are made on several at once and nothing here waits.
 * What a session adds goes in an array filled by index (an atomic counter
 * hands the index out, a flag publishes the shader). vkGetPipelineCacheData
 * is for when no thread makes pipelines any more. */
#define PGSM_CACHE_MAGIC   0x4d534750u /* "PGSM" */
#define PGSM_CACHE_VERSION 1u
#define PGSM_CACHE_HEADER  24u

typedef struct pgsm_cache_fresh
{
	uint64_t key;
	void *data;
	size_t size;
	retro_atomic_int_t ready;
} pgsm_cache_fresh;

typedef struct pgsm_pipeline_cache
{
	const unsigned char *data;   /* lent */
	const unsigned char *index;
	uint32_t n_index;
	pgsm_cache_fresh *fresh;
	retro_atomic_int_t n_fresh;
} pgsm_pipeline_cache;

/* The system the shaders are written for. (A GPU with what they need is on
 * one at least as new.) */
#define PGSM_SYSTEM (TARGET_OS_IPHONE ? AIR_IOS_14 : AIR_MACOS_11)

static uint32_t pgsm_u32(const unsigned char *at)
{
	uint32_t v;
	memcpy(&v, at, 4);
	return v;
}

static uint64_t pgsm_u64(const unsigned char *at)
{
	uint64_t v;
	memcpy(&v, at, 8);
	return v;
}

static int pgsm_cache_fresh_count(pgsm_pipeline_cache *c)
{
	const int n = retro_atomic_load_acquire_int(&c->n_fresh);
	return n > PGSM_CACHE_NEW ? PGSM_CACHE_NEW : n;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyPipelineCache(VkDevice device, VkPipelineCache cache, const VkAllocationCallbacks *alloc)
{
	pgsm_pipeline_cache *c = PGSM_PTR(pgsm_pipeline_cache, cache);
	int i, n;
	(void)device;
	(void)alloc;
	if (!c)
		return;
	n = pgsm_cache_fresh_count(c);
	for (i = 0; i < n; i++)
		if (retro_atomic_load_acquire_int(&c->fresh[i].ready))
			free(c->fresh[i].data);
	free(c->fresh);
	free(c);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkPipelineCache *cache)
{
	pgsm_pipeline_cache *c = (pgsm_pipeline_cache*)calloc(1, sizeof(*c));
	const unsigned char *data = (const unsigned char*)info->pInitialData;
	uint32_t i;
	(void)device;
	(void)alloc;
	*cache = VK_NULL_HANDLE;
	if (c)
		c->fresh = (pgsm_cache_fresh*)calloc(PGSM_CACHE_NEW, sizeof(*c->fresh));
	if (!c || !c->fresh)
	{
		free(c);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	retro_atomic_int_init(&c->n_fresh, 0);
	for (i = 0; i < PGSM_CACHE_NEW; i++)
		retro_atomic_int_init(&c->fresh[i].ready, 0);
	/* another version's, or another translator's: none of it */
	if (data && info->initialDataSize >= PGSM_CACHE_HEADER && pgsm_u32(data) == PGSM_CACHE_MAGIC
			&& pgsm_u32(data + 4) == PGSM_CACHE_VERSION && pgsm_u32(data + 8) == (uint32_t)SPVG_AIR_WRITES
			&& pgsm_u32(data + 12) == (uint32_t)PGSM_SYSTEM && pgsm_u32(data + 20) == (uint32_t)sizeof(spvg_air_info)
			&& PGSM_CACHE_HEADER + (uint64_t)pgsm_u32(data + 16) * 16 <= info->initialDataSize)
	{
		c->data = data;
		c->index = data + PGSM_CACHE_HEADER;
		c->n_index = pgsm_u32(data + 16);
		/* (a shader that would end past the data is no shader) */
		for (i = 0; i < c->n_index; i++)
		{
			const unsigned char *e = c->index + (size_t)i * 16;
			if ((uint64_t)pgsm_u32(e + 8) + pgsm_u32(e + 12) > info->initialDataSize
					|| pgsm_u32(e + 12) < sizeof(spvg_air_info))
				c->n_index = 0;
		}
	}
	*cache = PGSM_HANDLE(VkPipelineCache, c);
	return VK_SUCCESS;
}

/* A stage's shader: what it takes, and its library, the cache's or its own
 * to free. */
typedef struct pgsm_code
{
	spvg_air_info info;
	const void *data;
	size_t size;
	void *own;
} pgsm_code;

/* What the renderer's texel buffers hold, which Metal's shaders are made
 * for: by the stage and the place. pgsm_bind holds what is bound to it. */
typedef struct pgsm_texels
{
	spvg_air_texel texel;
	VkFormat format;
} pgsm_texels;
static const pgsm_texels pgsm_texels_known[2] = {
	{ { 0, 10, 8, 1, 0 },  VK_FORMAT_R8_UINT },     /* the reciprocals */
	{ { 0, 11, 32, 1, 0 }, VK_FORMAT_R32_SFLOAT }
};
#define PGSM_TEXELS (sizeof(pgsm_texels_known) / sizeof(pgsm_texels_known[0]))

static int pgsm_code_get(pgsm_device *d, pgsm_pipeline_cache *c, const VkPipelineShaderStageCreateInfo *stage, pgsm_code *code)
{
	const pgsm_shader_module *s = PGSM_PTR(pgsm_shader_module, stage->module);
	const VkSpecializationInfo *spec = stage->pSpecializationInfo;
	uint64_t key = pgsm_key_word(s->key, (uint32_t)stage->stage);
	const unsigned char *kept = NULL;
	size_t kept_size = 0, at;
	spvg_air_texel texels[PGSM_TEXELS];
	spvg_spec specs[32];
	unsigned n_specs = 0, i;
	air_blob blob;
	void *scratch;
	int failed;
	memset(code, 0, sizeof(*code));
	if (spec)
		for (i = 0; i < spec->mapEntryCount && n_specs < 32; i++)
		{
			uint32_t v = 0;
			if (spec->pMapEntries[i].size > 4)
			{
				pgsm_refuse(d, "a specialization constant wider than a word");
				return 0;
			}
			memcpy(&v, (const char*)spec->pData + spec->pMapEntries[i].offset, spec->pMapEntries[i].size);
			specs[n_specs].id = spec->pMapEntries[i].constantID;
			specs[n_specs++].value = v;
			key = pgsm_key_word(pgsm_key_word(key, spec->pMapEntries[i].constantID), v);
		}
	if (c)
	{
		uint32_t low = 0, high = c->n_index;
		const int n = pgsm_cache_fresh_count(c);
		while (low < high && !kept)
		{
			const uint32_t mid = low + (high - low) / 2;
			const unsigned char *e = c->index + (size_t)mid * 16;
			if (pgsm_u64(e) == key)
			{
				kept = c->data + pgsm_u32(e + 8);
				kept_size = pgsm_u32(e + 12);
			}
			else if (pgsm_u64(e) < key)
				low = mid + 1;
			else
				high = mid;
		}
		for (i = 0; i < (unsigned)n && !kept; i++)
			if (retro_atomic_load_acquire_int(&c->fresh[i].ready) && c->fresh[i].key == key)
			{
				kept = (const unsigned char*)c->fresh[i].data;
				kept_size = c->fresh[i].size;
			}
		if (kept)
		{
			memcpy(&code->info, kept, sizeof(code->info));
			code->data = kept + sizeof(code->info);
			code->size = kept_size - sizeof(code->info);
			retro_atomic_fetch_add_int(&d->counts[3], 1);
			return 1;
		}
	}
	/* (pipelines are made at load and on the pipeline workers, off the
	 * frame's threads: each translation has its own scratch) */
	scratch = malloc(spvg_air_scratch_size());
	if (!scratch)
		return 0;
	for (at = 0; at < PGSM_TEXELS; at++)
		texels[at] = pgsm_texels_known[at].texel;
	memset(&blob, 0, sizeof(blob));
	failed = spvg_air_from_spirv(scratch, s->words, s->count, PGSM_SYSTEM, PGSM_SIMD_LANES, specs, n_specs, texels, PGSM_TEXELS,
			&code->info, &blob);
	if (failed)
	{
		unsigned opcode = 0;
		char text[96];
		const int line = spvg_air_refused_at(scratch, &opcode);
		sprintf(text, "a shader was not translated (pgs_spv_air.c line %d, opcode %u)", line, opcode);
		pgsm_refuse(d, text);
	}
	free(scratch);
	if (!failed)
	{
		/* as the cache has it: what it takes, then the library */
		unsigned char *whole = (unsigned char*)malloc(sizeof(code->info) + blob.air_size);
		if (whole)
		{
			memcpy(whole, &code->info, sizeof(code->info));
			memcpy(whole + sizeof(code->info), blob.air_data, blob.air_size);
			code->data = whole + sizeof(code->info);
			code->size = blob.air_size;
			code->own = whole;
			retro_atomic_fetch_add_int(&d->counts[1], 1);
			if (c)
			{
				const int to = retro_atomic_fetch_add_int(&c->n_fresh, 1);
				if (to < PGSM_CACHE_NEW)
				{
					c->fresh[to].key = key;
					c->fresh[to].data = whole;
					c->fresh[to].size = sizeof(code->info) + blob.air_size;
					code->own = NULL;
					retro_atomic_store_release_int(&c->fresh[to].ready, 1);
				}
			}
		}
		else
			failed = 1;
	}
	air_blob_free(&blob);
	return !failed;
}

static int pgsm_cache_compare(const void *a, const void *b)
{
	const uint64_t x = ((const pgsm_cache_fresh*)a)->key, y = ((const pgsm_cache_fresh*)b)->key;
	return x < y ? -1 : x > y;
}

/* The cache's data, as vkCreatePipelineCache takes it back: what it was
 * given and what the session added, and the same bytes where that is
 * nothing. */
static VKAPI_ATTR VkResult VKAPI_CALL pgsm_GetPipelineCacheData(VkDevice device, VkPipelineCache cache, size_t *size, void *data)
{
	pgsm_pipeline_cache *c = PGSM_PTR(pgsm_pipeline_cache, cache);
	unsigned char *base = (unsigned char*)data, *index;
	const int n_fresh = c ? pgsm_cache_fresh_count(c) : 0;
	uint32_t head[6], n_index, old;
	uint64_t total, where;
	int i, kept = 0;
	(void)device;
	if (!c || (!n_fresh && !c->n_index))
	{
		*size = 0;
		return VK_SUCCESS;
	}
	/* sorted, and a shader two threads translated at once kept once */
	qsort(c->fresh, (size_t)n_fresh, sizeof(*c->fresh), pgsm_cache_compare);
	total = 0;
	for (i = 0; i < n_fresh; i++)
		if (!i || c->fresh[i].key != c->fresh[i - 1].key)
		{
			kept++;
			total += (c->fresh[i].size + 3) & ~(size_t)3;
		}
	for (old = 0; old < c->n_index; old++)
		total += (pgsm_u32(c->index + (size_t)old * 16 + 12) + 3u) & ~3u;
	n_index = c->n_index + (uint32_t)kept;
	where = PGSM_CACHE_HEADER + (uint64_t)n_index * 16;
	total += where;
	/* grown past what is worth keeping: the next session starts it over */
	if (total > PGSM_CACHE_MAX_BYTES)
	{
		n_index = 0;
		total = PGSM_CACHE_HEADER;
	}
	if (!base)
	{
		*size = (size_t)total;
		return VK_SUCCESS;
	}
	if (*size < total)
		return VK_INCOMPLETE;
	*size = (size_t)total;
	head[0] = PGSM_CACHE_MAGIC;
	head[1] = PGSM_CACHE_VERSION;
	head[2] = (uint32_t)SPVG_AIR_WRITES;
	head[3] = (uint32_t)PGSM_SYSTEM;
	head[4] = n_index;
	head[5] = (uint32_t)sizeof(spvg_air_info);
	memcpy(base, head, sizeof(head));
	if (!n_index)
		return VK_SUCCESS;
	index = base + PGSM_CACHE_HEADER;
	old = 0;
	i = 0;
	while (old < c->n_index || i < n_fresh)
	{
		const unsigned char *e = c->index + (size_t)old * 16;
		const void *from;
		uint32_t place[2];
		uint64_t key;
		if (i && i < n_fresh && c->fresh[i].key == c->fresh[i - 1].key)
		{
			i++;
			continue;
		}
		if (i >= n_fresh || (old < c->n_index && pgsm_u64(e) < c->fresh[i].key))
		{
			key = pgsm_u64(e);
			from = c->data + pgsm_u32(e + 8);
			place[1] = pgsm_u32(e + 12);
			old++;
		}
		else
		{
			key = c->fresh[i].key;
			from = c->fresh[i].data;
			place[1] = (uint32_t)c->fresh[i].size;
			i++;
		}
		place[0] = (uint32_t)where;
		memcpy(index, &key, 8);
		memcpy(index + 8, place, 8);
		index += 16;
		memcpy(base + where, from, place[1]);
		memset(base + where + place[1], 0, ((place[1] + 3u) & ~3u) - place[1]);
		where += (place[1] + 3u) & ~3u;
	}
	return VK_SUCCESS;
}

/* ---- pipelines ---- */

/* The function of a stage, retained, and what it takes in @out. */
static id pgsm_function(pgsm_device *d, pgsm_pipeline_cache *c, const VkPipelineShaderStageCreateInfo *stage, pgsm_stage *out)
{
	size_t t;
	id data, library, function = NULL, error = NULL;
	pgsm_code code;
	unsigned i;
	if (!pgsm_code_get(d, c, stage, &code))
		return NULL;
	out->info = code.info;
	for (i = 0; i < out->info.n_places; i++)
		for (t = 0; t < PGSM_TEXELS; t++)
			if (out->info.places[i].kind == SPVG_AIR_TEXELS && pgsm_texels_known[t].texel.set == out->info.places[i].set
					&& pgsm_texels_known[t].texel.binding == out->info.places[i].binding)
				out->texel_formats[i] = pgsm_texels_known[t].format;
	data = dispatch_data_create(code.data, code.size, NULL, NULL);
	library = PGSM_SEND(id, (id, SEL, id, id*))(d->dev, PGSM_SEL("newLibraryWithData:error:"), data, &error);
	pgsm_release(data);
	free(code.own);
	if (library)
		function = pgsm_send_id(library, "newFunctionWithName:",
				PGSM_SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), PGSM_SEL("stringWithUTF8String:"), "main0"));
	if (!function)
		pgsm_refuse_why(d, "Metal refused a shader", error);
	pgsm_release(library);
	return function;
}

static void pgsm_pipeline_free(pgsm_pipeline *p)
{
	if (!p)
		return;
	pgsm_release(p->state);
	free(p);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	pgsm_pipeline_free(PGSM_PTR(pgsm_pipeline, pipeline));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
		const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	VkResult worst = VK_SUCCESS;
	uint32_t k;
	(void)alloc;
	for (k = 0; k < count; k++)
	{
		const id pool = pgsm_pool_new();
		pgsm_pipeline *p = (pgsm_pipeline*)calloc(1, sizeof(*p));
		id function = NULL, error = NULL;
		if (p)
			function = pgsm_function(d, PGSM_PTR(pgsm_pipeline_cache, cache), &infos[k].stage, &p->stages[0]);
		if (function)
		{
			const uint32_t *size = p->stages[0].info.local_size;
			p->compute = 1;
			p->n_stages = 1;
			p->state = PGSM_SEND(id, (id, SEL, id, id*))(d->dev, PGSM_SEL("newComputePipelineStateWithFunction:error:"), function,
					&error);
			if (!p->state)
				pgsm_refuse_why(d, "the device refused a compute pipeline", error);
			else if (PGSM_SEND(pgsm_uint, (id, SEL))(p->state, PGSM_SEL("maxTotalThreadsPerThreadgroup"))
					< (pgsm_uint)size[0] * size[1] * size[2])
			{
				pgsm_refuse(d, "a compute shader's groups are larger than this device's");
				pgsm_release(p->state);
				p->state = NULL;
			}
			else if (p->stages[0].info.uses_simd
					&& PGSM_SEND(pgsm_uint, (id, SEL))(p->state, PGSM_SEL("threadExecutionWidth")) != PGSM_SIMD_LANES)
			{
				pgsm_refuse(d, "a compute shader's SIMD groups are not of 32 lanes");
				pgsm_release(p->state);
				p->state = NULL;
			}
			pgsm_release(function);
		}
		pgsm_pool_drain(pool);
		if (p && p->state)
		{
			retro_atomic_fetch_add_int(&d->counts[2], 1);
			pipelines[k] = PGSM_HANDLE(VkPipeline, p);
		}
		else
		{
			pgsm_pipeline_free(p);
			pipelines[k] = VK_NULL_HANDLE;
			worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
	}
	return worst;
}

static pgsm_uint pgsm_blend(VkBlendFactor factor)
{
	/* (zero, one, the source's colour and one less it, ...) */
	static const uint8_t map[15] = { 0, 1, 2, 3, 6, 7, 4, 5, 8, 9, 11, 12, 13, 14, 10 };
	return (unsigned)factor < 15 ? map[factor] : 1;
}

static pgsm_pipeline *pgsm_graphics_pipeline(pgsm_device *d, pgsm_pipeline_cache *c, const VkGraphicsPipelineCreateInfo *info,
		const pgsm_render_pass *pass)
{
	pgsm_pipeline *p = (pgsm_pipeline*)calloc(1, sizeof(*p));
	id functions[2] = { NULL, NULL }, desc, color, error = NULL;
	int failed = !p;
	uint32_t i;
	for (i = 0; i < info->stageCount && !failed; i++)
	{
		const int which = info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT ? 0
			: info->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT ? 1 : -1;
		if (which < 0 || functions[which])
			failed = 1;
		else if (!(functions[which] = pgsm_function(d, c, &info->pStages[i], &p->stages[which])))
			failed = 1;
	}
	if (failed || !functions[0])
	{
		pgsm_release(functions[0]);
		pgsm_release(functions[1]);
		free(p);
		return NULL;
	}
	p->n_stages = functions[1] ? 2 : 1;
	desc = pgsm_make("MTLRenderPipelineDescriptor");
	pgsm_set_id(desc, "setVertexFunction:", functions[0]);
	if (functions[1])
		pgsm_set_id(desc, "setFragmentFunction:", functions[1]);

	if (info->pVertexInputState && info->pVertexInputState->vertexAttributeDescriptionCount)
		failed = 1;
	switch (info->pInputAssemblyState ? info->pInputAssemblyState->topology : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
	{
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: p->primitive = PGSM_STRIP; break;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:  p->primitive = PGSM_TRIANGLES; break;
		default: failed = 1; break;
	}
	if (info->pRasterizationState)
	{
		const VkPipelineRasterizationStateCreateInfo *r = info->pRasterizationState;
		p->cull = r->cullMode == VK_CULL_MODE_FRONT_BIT ? 1 : r->cullMode == VK_CULL_MODE_BACK_BIT ? 2 : 0;
		/* (the position's y is turned over and the picture is the same one: a
		 * triangle turns on the screen as it does on Vulkan) */
		p->winding = r->frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE;
	}
	color = pgsm_send_uint(pgsm_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
	pgsm_set_uint(color, "setPixelFormat:", pgsm_format(pass->format, NULL));
	if (info->pColorBlendState && info->pColorBlendState->attachmentCount)
	{
		const VkPipelineColorBlendAttachmentState *from = info->pColorBlendState->pAttachments;
		const unsigned mask = from->colorWriteMask;
		/* (red is the lowest bit there and the highest here) */
		pgsm_set_uint(color, "setWriteMask:", (mask & 1u) << 3 | (mask & 2u) << 1 | (mask & 4u) >> 1 | (mask & 8u) >> 3);
		if (from->blendEnable)
		{
			if (from->colorBlendOp > VK_BLEND_OP_MAX || from->alphaBlendOp > VK_BLEND_OP_MAX)
				failed = 1;
			pgsm_set_bool(color, "setBlendingEnabled:", 1);
			pgsm_set_uint(color, "setSourceRGBBlendFactor:", pgsm_blend(from->srcColorBlendFactor));
			pgsm_set_uint(color, "setDestinationRGBBlendFactor:", pgsm_blend(from->dstColorBlendFactor));
			pgsm_set_uint(color, "setSourceAlphaBlendFactor:", pgsm_blend(from->srcAlphaBlendFactor));
			pgsm_set_uint(color, "setDestinationAlphaBlendFactor:", pgsm_blend(from->dstAlphaBlendFactor));
			/* (add, subtract, reverse subtract, min, max: the same) */
			pgsm_set_uint(color, "setRgbBlendOperation:", (pgsm_uint)from->colorBlendOp);
			pgsm_set_uint(color, "setAlphaBlendOperation:", (pgsm_uint)from->alphaBlendOp);
		}
	}
	if (failed)
		pgsm_refuse(d, "a graphics pipeline of a kind not known here");
	else
	{
		p->state = PGSM_SEND(id, (id, SEL, id, id*))(d->dev, PGSM_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
		if (!p->state)
			pgsm_refuse_why(d, "the device refused a graphics pipeline", error);
	}
	pgsm_release(desc);
	pgsm_release(functions[0]);
	pgsm_release(functions[1]);
	if (!p->state)
	{
		pgsm_pipeline_free(p);
		return NULL;
	}
	retro_atomic_fetch_add_int(&d->counts[2], 1);
	return p;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
		const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
	VkResult worst = VK_SUCCESS;
	uint32_t k;
	(void)alloc;
	for (k = 0; k < count; k++)
	{
		const id pool = pgsm_pool_new();
		pgsm_pipeline *p = pgsm_graphics_pipeline(PGSM_PTR(pgsm_device, device), PGSM_PTR(pgsm_pipeline_cache, cache), &infos[k],
				PGSM_PTR(pgsm_render_pass, infos[k].renderPass));
		pgsm_pool_drain(pool);
		pipelines[k] = PGSM_HANDLE(VkPipeline, p);
		if (!p)
			worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	return worst;
}

/* ---- descriptor pools, sets, update templates ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkDescriptorPool *pool)
{
	pgsm_pool *p = (pgsm_pool*)calloc(1, sizeof(*p));
	(void)device;
	(void)alloc;
	if (p)
		p->sets = (pgsm_set*)malloc((info->maxSets ? info->maxSets : 1) * sizeof(*p->sets));
	if (!p || !p->sets)
	{
		free(p);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	p->max_sets = info->maxSets;
	*pool = PGSM_HANDLE(VkDescriptorPool, p);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyDescriptorPool(VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks *alloc)
{
	pgsm_pool *p = PGSM_PTR(pgsm_pool, pool);
	(void)device;
	(void)alloc;
	if (!p)
		return;
	free(p->sets);
	free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_ResetDescriptorPool(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
	(void)device;
	(void)flags;
	PGSM_PTR(pgsm_pool, pool)->n_sets = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_AllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info,
		VkDescriptorSet *sets)
{
	pgsm_pool *p = PGSM_PTR(pgsm_pool, info->descriptorPool);
	uint32_t i;
	(void)device;
	for (i = 0; i < info->descriptorSetCount; i++)
	{
		pgsm_set *s;
		unsigned b;
		if (p->n_sets >= p->max_sets)
			return VK_ERROR_OUT_OF_POOL_MEMORY;
		s = &p->sets[p->n_sets++];
		s->layout = *PGSM_PTR(pgsm_set_layout, info->pSetLayouts[i]);
		memset(s->slots, 0, sizeof(s->slots));
		for (b = 0; b < PGSM_MAX_BINDINGS; b++)
			s->slots[b].sampler = s->layout.bindings[b].immutable;
		sets[i] = PGSM_HANDLE(VkDescriptorSet, s);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateDescriptorUpdateTemplate(VkDevice device,
		const VkDescriptorUpdateTemplateCreateInfo *info, const VkAllocationCallbacks *alloc,
		VkDescriptorUpdateTemplate *update_template)
{
	pgsm_template *t;
	(void)alloc;
	if (info->descriptorUpdateEntryCount > PGSM_MAX_BINDINGS
			|| info->templateType != VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET)
	{
		pgsm_refuse(PGSM_PTR(pgsm_device, device), "a descriptor update template of a kind not known here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	t = (pgsm_template*)calloc(1, sizeof(*t));
	if (!t)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	t->count = info->descriptorUpdateEntryCount;
	memcpy(t->entries, info->pDescriptorUpdateEntries, t->count * sizeof(t->entries[0]));
	*update_template = PGSM_HANDLE(VkDescriptorUpdateTemplate, t);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyDescriptorUpdateTemplate(VkDevice device, VkDescriptorUpdateTemplate update_template,
		const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_template, update_template));
}

/* One descriptor of @set, from what Vulkan has of it at @at */
static void pgsm_write(pgsm_device *d, pgsm_set *set, uint32_t binding, VkDescriptorType type, const void *at)
{
	pgsm_slot *slot;
	if (binding >= PGSM_MAX_BINDINGS)
		return;
	slot = &set->slots[binding];
	switch (type)
	{
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
		{
			const VkDescriptorBufferInfo *from = (const VkDescriptorBufferInfo*)at;
			const pgsm_buffer *b = PGSM_PTR(pgsm_buffer, from->buffer);
			slot->buffer = b ? b->buffer : NULL;
			slot->offset = b ? b->offset + from->offset : 0;
			break;
		}
		case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
		{
			const pgsm_buffer_view *v = PGSM_PTR(pgsm_buffer_view, *(const VkBufferView*)at);
			slot->buffer = v ? v->buffer->buffer : NULL;
			slot->offset = v ? v->buffer->offset + v->offset : 0;
			slot->format = v ? v->format : VK_FORMAT_UNDEFINED;
			break;
		}
		case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
		case VK_DESCRIPTOR_TYPE_SAMPLER:
		{
			const VkDescriptorImageInfo *from = (const VkDescriptorImageInfo*)at;
			if (type != VK_DESCRIPTOR_TYPE_SAMPLER)
			{
				const pgsm_image_view *v = PGSM_PTR(pgsm_image_view, from->imageView);
				slot->texture = v ? v->texture : NULL;
				slot->is_array = v && v->is_array;
			}
			if ((type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || type == VK_DESCRIPTOR_TYPE_SAMPLER)
					&& !set->layout.bindings[binding].immutable)
				slot->sampler = (id)(uintptr_t)from->sampler;
			break;
		}
		default:
			pgsm_refuse(d, "a descriptor of a kind not known here");
			break;
	}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_UpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet descriptor_set,
		VkDescriptorUpdateTemplate update_template, const void *data)
{
	const pgsm_template *t = PGSM_PTR(pgsm_template, update_template);
	unsigned i, k;
	for (i = 0; i < t->count; i++)
	{
		const VkDescriptorUpdateTemplateEntry *e = &t->entries[i];
		for (k = 0; k < e->descriptorCount; k++)
			pgsm_write(PGSM_PTR(pgsm_device, device), PGSM_PTR(pgsm_set, descriptor_set), e->dstBinding + e->dstArrayElement + k,
					e->descriptorType, (const char*)data + e->offset + k * e->stride);
	}
}

/* (the textures of a pass, a run of them at a time) */
static VKAPI_ATTR void VKAPI_CALL pgsm_UpdateDescriptorSets(VkDevice device, uint32_t count,
		const VkWriteDescriptorSet *writes, uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
	uint32_t i, k;
	(void)copies;
	if (copy_count)
		pgsm_refuse(PGSM_PTR(pgsm_device, device), "a copy of descriptors");
	for (i = 0; i < count; i++)
	{
		const VkWriteDescriptorSet *w = &writes[i];
		if (w->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
			pgsm_refuse(PGSM_PTR(pgsm_device, device), "a descriptor write of a kind not known here");
		else
			for (k = 0; k < w->descriptorCount; k++)
				pgsm_write(PGSM_PTR(pgsm_device, device), PGSM_PTR(pgsm_set, w->dstSet), w->dstBinding + w->dstArrayElement + k,
						w->descriptorType, &w->pImageInfo[k]);
	}
}

/* ---- command buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkCommandPool *pool)
{
	pgsm_command_pool *p = (pgsm_command_pool*)calloc(1, sizeof(*p));
	(void)device;
	(void)info;
	(void)alloc;
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*pool = PGSM_HANDLE(VkCommandPool, p);
	return VK_SUCCESS;
}

static void pgsm_end_encoder(pgsm_command_buffer *cb)
{
	if (!cb->encoder)
		return;
	pgsm_send(cb->encoder, "endEncoding");
	pgsm_release(cb->encoder);
	cb->encoder = NULL;
	cb->encoding = PGSM_NO_ENCODER;
}

/* what was recorded and not submitted let go */
static void pgsm_abandon(pgsm_command_buffer *cb)
{
	pgsm_end_encoder(cb);
	pgsm_release(cb->commands);
	cb->commands = NULL;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *alloc)
{
	pgsm_command_pool *p = PGSM_PTR(pgsm_command_pool, pool);
	pgsm_command_buffer *cb, *next;
	(void)device;
	(void)alloc;
	if (!p)
		return;
	for (cb = p->buffers; cb; cb = next)
	{
		next = cb->next;
		pgsm_abandon(cb);
		free(cb);
	}
	free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_ResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
	(void)device;
	(void)pool;
	(void)flags;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_TrimCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolTrimFlags flags)
{
	(void)device;
	(void)pool;
	(void)flags;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_AllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
		VkCommandBuffer *buffers)
{
	pgsm_command_pool *p = PGSM_PTR(pgsm_command_pool, info->commandPool);
	uint32_t i;
	for (i = 0; i < info->commandBufferCount; i++)
	{
		pgsm_command_buffer *cb;
		for (cb = p->buffers; cb; cb = cb->next)
			if (cb->free)
				break;
		if (!cb)
		{
			cb = (pgsm_command_buffer*)calloc(1, sizeof(*cb));
			if (!cb)
				return VK_ERROR_OUT_OF_HOST_MEMORY;
			cb->dev = PGSM_PTR(pgsm_device, device);
			cb->next = p->buffers;
			p->buffers = cb;
		}
		cb->free = 0;
		buffers[i] = PGSM_HANDLE(VkCommandBuffer, cb);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
		const VkCommandBuffer *buffers)
{
	uint32_t i;
	(void)device;
	(void)pool;
	for (i = 0; i < count; i++)
		if (buffers[i])
		{
			pgsm_abandon(PGSM_PTR(pgsm_command_buffer, buffers[i]));
			PGSM_PTR(pgsm_command_buffer, buffers[i])->free = 1;
		}
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_BeginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	id pool;
	(void)info;
	pgsm_abandon(cb);
	pool = pgsm_pool_new();
	cb->commands = pgsm_retain(pgsm_send(cb->dev->queue, "commandBuffer"));
	pgsm_pool_drain(pool);
	memset(cb->bound, 0, sizeof(cb->bound));
	memset(cb->blend, 0, sizeof(cb->blend));
	return cb->commands ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EndCommandBuffer(VkCommandBuffer buffer)
{
	pgsm_end_encoder(PGSM_PTR(pgsm_command_buffer, buffer));
	return VK_SUCCESS;
}

/* A new encoder has nothing set. */
static void pgsm_encoder_begun(pgsm_command_buffer *cb, int what)
{
	cb->encoding = what;
	cb->has_pipeline = NULL;
	cb->has_view = 0;
	memset(cb->rows, 0, sizeof(cb->rows));
	cb->bound[what == PGSM_COMPUTE].sets_dirty = cb->bound[what == PGSM_COMPUTE].push_dirty = 1;
}

/* The encoder for copies or for dispatches: the one there is, or one begun
 * (none is asked for inside a render pass). */
static id pgsm_encoder(pgsm_command_buffer *cb, int what)
{
	id pool;
	if (cb->encoding == what)
		return cb->encoder;
	pgsm_end_encoder(cb);
	pool = pgsm_pool_new();
	if (what == PGSM_BLIT)
		cb->encoder = pgsm_send(cb->commands, "blitCommandEncoder");
	else
		/* (dispatches side by side: the renderer says what waits for what) */
		cb->encoder = pgsm_send_uint(cb->commands, "computeCommandEncoderWithDispatchType:", PGSM_CONCURRENT);
	pgsm_retain(cb->encoder);
	pgsm_pool_drain(pool);
	pgsm_encoder_begun(cb, what);
	return cb->encoder;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint bind_point, VkPipeline pipeline)
{
	PGSM_PTR(pgsm_command_buffer, buffer)->bound[bind_point == VK_PIPELINE_BIND_POINT_COMPUTE].pipeline
		= PGSM_PTR(pgsm_pipeline, pipeline);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint bind_point,
		VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count,
		const uint32_t *offsets)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
	uint32_t i;
	(void)layout;
	(void)offset_count;
	(void)offsets;
	for (i = 0; i < count && first + i < PGSM_MAX_SETS; i++)
		cb->bound[point].sets[first + i] = PGSM_PTR(pgsm_set, sets[i]);
	cb->bound[point].sets_dirty = 1;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdPushConstants(VkCommandBuffer buffer, VkPipelineLayout layout, VkShaderStageFlags stages,
		uint32_t offset, uint32_t size, const void *values)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	(void)layout;
	(void)stages;
	if (offset + size > PGSM_MAX_PUSH_BYTES)
		return;
	memcpy(cb->push + offset, values, size);
	cb->bound[0].push_dirty = cb->bound[1].push_dirty = 1;
}

static void pgsm_put_buffer(pgsm_command_buffer *cb, unsigned row, unsigned stage, unsigned at, id buffer, VkDeviceSize offset)
{
	pgsm_row *has = &cb->rows[row];
	if (has->buffers[at] == buffer)
	{
		if (has->offsets[at] == offset)
			return;
		PGSM_SEND(void, (id, SEL, pgsm_uint, pgsm_uint))(cb->encoder, cb->dev->sel.offset[stage], (pgsm_uint)offset, at);
	}
	else
		PGSM_SEND(void, (id, SEL, id, pgsm_uint, pgsm_uint))(cb->encoder, cb->dev->sel.buffer[stage], buffer, (pgsm_uint)offset, at);
	has->buffers[at] = buffer;
	has->offsets[at] = offset;
}

/* What stage @row of the bound pipeline reads and writes, set on the
 * encoder where it is not there yet. */
static int pgsm_bind(pgsm_command_buffer *cb, unsigned point, unsigned row, int push_only)
{
	pgsm_device *d = cb->dev;
	const pgsm_stage *s = &cb->bound[point].pipeline->stages[row];
	const unsigned stage = point ? 2 : row;
	pgsm_row *has = &cb->rows[row];
	unsigned i;
	for (i = 0; i < s->info.n_places; i++)
	{
		const spvg_air_place *p = &s->info.places[i];
		const pgsm_set *set;
		const pgsm_slot *slot;
		if (p->kind == SPVG_AIR_PUSH)
		{
			PGSM_SEND(void, (id, SEL, const void*, pgsm_uint, pgsm_uint))(cb->encoder, d->sel.bytes[stage], cb->push,
					PGSM_MAX_PUSH_BYTES, p->index);
			has->buffers[p->index] = NULL;
			continue;
		}
		if (push_only)
			continue;
		set = p->set < PGSM_MAX_SETS && p->binding < PGSM_MAX_BINDINGS ? cb->bound[point].sets[p->set] : NULL;
		slot = set ? &set->slots[p->binding] : NULL;
		switch (p->kind)
		{
			case SPVG_AIR_TEXTURE:
			{
				/* (a texture that is bound twice, as one and as one of layers:
				 * the shader reads the one it is) */
				id texture = slot ? slot->texture : NULL;
				if (!slot)
					goto missing;
				if (!texture || slot->is_array != p->is_array)
				{
					if (p->is_written)
						goto missing;
					texture = d->blank[p->is_array != 0];
				}
				if (has->textures[p->index] != texture)
					PGSM_SEND(void, (id, SEL, id, pgsm_uint))(cb->encoder, d->sel.texture[stage], texture, p->index);
				has->textures[p->index] = texture;
				break;
			}
			case SPVG_AIR_SAMPLER:
				if (!slot || !slot->sampler)
					goto missing;
				if (has->samplers[p->index] != slot->sampler)
					PGSM_SEND(void, (id, SEL, id, pgsm_uint))(cb->encoder, d->sel.sampler[stage], slot->sampler, p->index);
				has->samplers[p->index] = slot->sampler;
				break;
			default:
			{
				if (!slot || !slot->buffer)
					goto missing;
				if (p->kind == SPVG_AIR_TEXELS && slot->format != s->texel_formats[i])
				{
					pgsm_refuse(d, "a texel buffer of another format than its shader was made for");
					return 0;
				}
				pgsm_put_buffer(cb, row, stage, p->index, slot->buffer, slot->offset);
				break;
			}
		}
	}
	return 1;
missing:
	pgsm_refuse(d, "a shader reads what no descriptor set has");
	return 0;
}

/* What a draw (@point 0) or a dispatch (1) uses, set on the encoder: only
 * what changed since the last one. */
static int pgsm_flush(pgsm_command_buffer *cb, unsigned point)
{
	const pgsm_pipeline *p = cb->bound[point].pipeline;
	const int all = cb->has_pipeline != p || cb->bound[point].sets_dirty;
	pgsm_device *d = cb->dev;
	unsigned i;
	if (!p)
		return 0;
	if (cb->has_pipeline != p)
	{
		if (point)
			PGSM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.compute_state, p->state);
		else
		{
			PGSM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.render_state, p->state);
			PGSM_SEND(void, (id, SEL, pgsm_uint))(cb->encoder, d->sel.cull, p->cull);
			PGSM_SEND(void, (id, SEL, pgsm_uint))(cb->encoder, d->sel.winding, p->winding);
		}
	}
	if (all || cb->bound[point].push_dirty)
		for (i = 0; i < p->n_stages; i++)
			if (!pgsm_bind(cb, point, i, !all))
				return 0;
	cb->has_pipeline = p;
	cb->bound[point].sets_dirty = cb->bound[point].push_dirty = 0;
	return 1;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdDispatch(VkCommandBuffer buffer, uint32_t x, uint32_t y, uint32_t z)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	pgsm_size groups, threads;
	if (!x || !y || !z)
		return;
	pgsm_encoder(cb, PGSM_COMPUTE);
	if (!pgsm_flush(cb, 1))
		return;
	groups.width = x;
	groups.height = y;
	groups.depth = z;
	threads.width = cb->has_pipeline->stages[0].info.local_size[0];
	threads.height = cb->has_pipeline->stages[0].info.local_size[1];
	threads.depth = cb->has_pipeline->stages[0].info.local_size[2];
	PGSM_SEND(void, (id, SEL, pgsm_size, pgsm_size))(cb->encoder, cb->dev->sel.dispatch, groups, threads);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdDispatchIndirect(VkCommandBuffer buffer, VkBuffer arguments, VkDeviceSize offset)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const pgsm_buffer *b = PGSM_PTR(pgsm_buffer, arguments);
	pgsm_size threads;
	pgsm_encoder(cb, PGSM_COMPUTE);
	if (!pgsm_flush(cb, 1))
		return;
	threads.width = cb->has_pipeline->stages[0].info.local_size[0];
	threads.height = cb->has_pipeline->stages[0].info.local_size[1];
	threads.depth = cb->has_pipeline->stages[0].info.local_size[2];
	PGSM_SEND(void, (id, SEL, id, pgsm_uint, pgsm_size))(cb->encoder, cb->dev->sel.dispatch_indirect, b->buffer,
			(pgsm_uint)(b->offset + offset), threads);
}

static void pgsm_copy(id encoder, id from, VkDeviceSize from_offset, id to, VkDeviceSize to_offset, VkDeviceSize size)
{
	PGSM_SEND(void, (id, SEL, id, pgsm_uint, id, pgsm_uint, pgsm_uint))(encoder,
			PGSM_SEL("copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:"), from, (pgsm_uint)from_offset, to,
			(pgsm_uint)to_offset, (pgsm_uint)size);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdCopyBuffer(VkCommandBuffer buffer, VkBuffer source, VkBuffer destination,
		uint32_t count, const VkBufferCopy *regions)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const pgsm_buffer *src = PGSM_PTR(pgsm_buffer, source), *dst = PGSM_PTR(pgsm_buffer, destination);
	uint32_t i;
	for (i = 0; i < count; i++)
	{
		const VkBufferCopy *r = &regions[i];
		/* (macOS copies whole words) */
		if ((r->srcOffset | r->dstOffset | r->size) & 3)
			pgsm_refuse(cb->dev, "a copy of less than whole words");
		else if (r->size)
			pgsm_copy(pgsm_encoder(cb, PGSM_BLIT), src->buffer, src->offset + r->srcOffset, dst->buffer, dst->offset + r->dstOffset,
					r->size);
	}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdFillBuffer(VkCommandBuffer buffer, VkBuffer destination, VkDeviceSize offset,
		VkDeviceSize size, uint32_t value)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const pgsm_buffer *dst = PGSM_PTR(pgsm_buffer, destination);
	pgsm_range range;
	if (size == VK_WHOLE_SIZE)
		size = (dst->size - offset) & ~(VkDeviceSize)3;
	if (!size)
		return;
	/* (Metal fills with one byte: the renderer, with zeros or ones) */
	if (value != (value & 255u) * 0x01010101u)
	{
		pgsm_refuse(cb->dev, "a buffer filled with more than one byte's value");
		return;
	}
	range.location = (pgsm_uint)(dst->offset + offset);
	range.length = (pgsm_uint)size;
	PGSM_SEND(void, (id, SEL, id, pgsm_range, uint8_t))(pgsm_encoder(cb, PGSM_BLIT), PGSM_SEL("fillBuffer:range:value:"),
			dst->buffer, range, (uint8_t)value);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdPipelineBarrier2(VkCommandBuffer buffer, const VkDependencyInfo *info)
{
	/* Between encoders Metal keeps the order of writes and reads itself.
	 * Within one of dispatches that run side by side it is told. */
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	VkPipelineStageFlags2 stages = 0;
	uint32_t i;
	if (cb->encoding != PGSM_COMPUTE)
		return;
	for (i = 0; i < info->memoryBarrierCount; i++)
		stages |= info->pMemoryBarriers[i].dstStageMask;
	for (i = 0; i < info->bufferMemoryBarrierCount; i++)
		stages |= info->pBufferMemoryBarriers[i].dstStageMask;
	for (i = 0; i < info->imageMemoryBarrierCount; i++)
		stages |= info->pImageMemoryBarriers[i].dstStageMask;
	/* (what says how many groups are dispatched is read before any of them
	 * runs: another encoder is after all of this one) */
	if (stages & (VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT))
		pgsm_end_encoder(cb);
	else if (stages & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)
		PGSM_SEND(void, (id, SEL, pgsm_uint))(cb->encoder, cb->dev->sel.barrier, PGSM_SCOPE_ALL);
}

/* ---- render passes and drawing ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2 *info,
		const VkAllocationCallbacks *alloc, VkRenderPass *pass)
{
	pgsm_render_pass *p;
	(void)alloc;
	if (info->subpassCount != 1 || info->attachmentCount != 1 || info->pSubpasses->colorAttachmentCount != 1)
	{
		pgsm_refuse(PGSM_PTR(pgsm_device, device), "a render pass of a kind not known here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	p = (pgsm_render_pass*)calloc(1, sizeof(*p));
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	p->format = info->pAttachments->format;
	p->load = info->pAttachments->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? PGSM_LOAD_CLEAR
		: info->pAttachments->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? PGSM_LOAD : PGSM_LOAD_NOT;
	p->store = info->pAttachments->storeOp == VK_ATTACHMENT_STORE_OP_STORE ? PGSM_STORE : PGSM_STORE_NOT;
	*pass = PGSM_HANDLE(VkRenderPass, p);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyRenderPass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_render_pass, pass));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkFramebuffer *framebuffer)
{
	pgsm_framebuffer *f = (pgsm_framebuffer*)calloc(1, sizeof(*f));
	(void)device;
	(void)alloc;
	if (!f || info->attachmentCount != 1)
	{
		free(f);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	f->view = PGSM_PTR(pgsm_image_view, info->pAttachments[0]);
	f->width = info->width;
	f->height = info->height;
	*framebuffer = PGSM_HANDLE(VkFramebuffer, f);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_framebuffer, framebuffer));
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo *info,
		VkSubpassContents contents)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const pgsm_render_pass *p = PGSM_PTR(pgsm_render_pass, info->renderPass);
	const pgsm_framebuffer *f = PGSM_PTR(pgsm_framebuffer, info->framebuffer);
	const id pool = pgsm_pool_new(), desc = pgsm_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");
	const id to = pgsm_send_uint(pgsm_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
	(void)contents;
	pgsm_set_id(to, "setTexture:", f->view->image->texture);
	if (f->view->base_level)
		pgsm_set_uint(to, "setLevel:", f->view->base_level);
	if (f->view->base_layer)
		pgsm_set_uint(to, "setSlice:", f->view->base_layer);
	pgsm_set_uint(to, "setLoadAction:", p->load);
	pgsm_set_uint(to, "setStoreAction:", p->store);
	if (p->load == PGSM_LOAD_CLEAR && info->clearValueCount)
	{
		pgsm_color clear;
		clear.red = info->pClearValues[0].color.float32[0];
		clear.green = info->pClearValues[0].color.float32[1];
		clear.blue = info->pClearValues[0].color.float32[2];
		clear.alpha = info->pClearValues[0].color.float32[3];
		PGSM_SEND(void, (id, SEL, pgsm_color))(to, PGSM_SEL("setClearColor:"), clear);
	}
	pgsm_end_encoder(cb);
	cb->encoder = pgsm_retain(pgsm_send_id(cb->commands, "renderCommandEncoderWithDescriptor:", desc));
	cb->target_width = f->width;
	cb->target_height = f->height;
	pgsm_encoder_begun(cb, PGSM_RENDER);
	pgsm_pool_drain(pool);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdEndRenderPass(VkCommandBuffer buffer)
{
	pgsm_end_encoder(PGSM_PTR(pgsm_command_buffer, buffer));
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdSetViewport(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkViewport *viewports)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	if (first || !count)
		return;
	cb->viewport.x = viewports[0].x;
	cb->viewport.y = viewports[0].y;
	cb->viewport.width = viewports[0].width;
	cb->viewport.height = viewports[0].height;
	cb->viewport.znear = viewports[0].minDepth;
	cb->viewport.zfar = viewports[0].maxDepth;
	cb->has_view = 0;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdSetScissor(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	if (first || !count)
		return;
	cb->scissor = scissors[0];
	cb->has_view = 0;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdSetBlendConstants(VkCommandBuffer buffer, const float constants[4])
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	memcpy(cb->blend, constants, sizeof(cb->blend));
	cb->has_view = 0;
}

/* The viewport, the scissor and the blend colour on the encoder; 0: nothing would be drawn.
 * (Metal takes no scissor outside what is drawn into, or an empty one.) */
static int pgsm_view(pgsm_command_buffer *cb)
{
	const int64_t x0 = cb->scissor.offset.x > 0 ? cb->scissor.offset.x : 0;
	const int64_t y0 = cb->scissor.offset.y > 0 ? cb->scissor.offset.y : 0;
	int64_t x1 = (int64_t)cb->scissor.offset.x + cb->scissor.extent.width;
	int64_t y1 = (int64_t)cb->scissor.offset.y + cb->scissor.extent.height;
	pgsm_rect r;
	if (x1 > cb->target_width)
		x1 = cb->target_width;
	if (y1 > cb->target_height)
		y1 = cb->target_height;
	if (x1 <= x0 || y1 <= y0)
		return 0;
	if (cb->has_view)
		return 1;
	r.x = (pgsm_uint)x0;
	r.y = (pgsm_uint)y0;
	r.width = (pgsm_uint)(x1 - x0);
	r.height = (pgsm_uint)(y1 - y0);
	PGSM_SEND(void, (id, SEL, pgsm_viewport))(cb->encoder, cb->dev->sel.viewport, cb->viewport);
	PGSM_SEND(void, (id, SEL, pgsm_rect))(cb->encoder, cb->dev->sel.scissor, r);
	PGSM_SEND(void, (id, SEL, float, float, float, float))(cb->encoder, cb->dev->sel.blend, cb->blend[0], cb->blend[1],
			cb->blend[2], cb->blend[3]);
	cb->has_view = 1;
	return 1;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instances, uint32_t first_vertex,
		uint32_t first_instance)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	pgsm_device *d = cb->dev;
	if (!vertices || !instances || cb->encoding != PGSM_RENDER || !pgsm_view(cb) || !pgsm_flush(cb, 0))
		return;
	if (first_instance)
		pgsm_refuse(d, "a draw from another instance than the first");
	else if (instances > 1)
		PGSM_SEND(void, (id, SEL, pgsm_uint, pgsm_uint, pgsm_uint, pgsm_uint))(cb->encoder, d->sel.draw_instances,
				cb->has_pipeline->primitive, first_vertex, vertices, instances);
	else
		PGSM_SEND(void, (id, SEL, pgsm_uint, pgsm_uint, pgsm_uint))(cb->encoder, d->sel.draw, cb->has_pipeline->primitive,
				first_vertex, vertices);
}

/* ---- copies of images ---- */

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer source, VkImage destination,
		VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	const pgsm_buffer *src = PGSM_PTR(pgsm_buffer, source);
	const pgsm_image *dst = PGSM_PTR(pgsm_image, destination);
	unsigned bytes = 0;
	uint32_t i, k;
	(void)layout;
	pgsm_format(dst->format, &bytes);
	for (i = 0; i < count; i++)
	{
		const VkBufferImageCopy *r = &regions[i];
		const pgsm_uint pitch = (pgsm_uint)(r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width) * bytes;
		const pgsm_uint image = pitch * (r->bufferImageHeight ? r->bufferImageHeight : r->imageExtent.height);
		pgsm_size size;
		pgsm_origin at;
		size.width = r->imageExtent.width;
		size.height = r->imageExtent.height;
		size.depth = 1;
		at.x = (pgsm_uint)r->imageOffset.x;
		at.y = (pgsm_uint)r->imageOffset.y;
		at.z = 0;
		for (k = 0; k < r->imageSubresource.layerCount; k++)
			PGSM_SEND(void, (id, SEL, id, pgsm_uint, pgsm_uint, pgsm_uint, pgsm_size, id, pgsm_uint, pgsm_uint, pgsm_origin))(
					pgsm_encoder(cb, PGSM_BLIT),
					PGSM_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
						"toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
					src->buffer, (pgsm_uint)(src->offset + r->bufferOffset) + k * image, pitch, image, size, dst->texture,
					r->imageSubresource.baseArrayLayer + k, r->imageSubresource.mipLevel, at);
	}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_CmdCopyImage(VkCommandBuffer buffer, VkImage source, VkImageLayout source_layout,
		VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageCopy *regions)
{
	pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, buffer);
	uint32_t i, k;
	(void)source_layout;
	(void)destination_layout;
	for (i = 0; i < count; i++)
	{
		const VkImageCopy *r = &regions[i];
		pgsm_origin from, to;
		pgsm_size size;
		from.x = (pgsm_uint)r->srcOffset.x;
		from.y = (pgsm_uint)r->srcOffset.y;
		to.x = (pgsm_uint)r->dstOffset.x;
		to.y = (pgsm_uint)r->dstOffset.y;
		from.z = to.z = 0;
		size.width = r->extent.width;
		size.height = r->extent.height;
		size.depth = 1;
		for (k = 0; k < r->srcSubresource.layerCount; k++)
			PGSM_SEND(void, (id, SEL, id, pgsm_uint, pgsm_uint, pgsm_origin, pgsm_size, id, pgsm_uint, pgsm_uint, pgsm_origin))(
					pgsm_encoder(cb, PGSM_BLIT),
					PGSM_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
						"toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
					PGSM_PTR(pgsm_image, source)->texture, r->srcSubresource.baseArrayLayer + k, r->srcSubresource.mipLevel, from, size,
					PGSM_PTR(pgsm_image, destination)->texture, r->dstSubresource.baseArrayLayer + k, r->dstSubresource.mipLevel, to);
	}
}

/* ---- the queue, and what waits for it ---- */

/* (numbers go round: one is after another by less than half of them) */
#define PGSM_NEXT(serial)     ((int)((unsigned)(serial) + 1u))
#define PGSM_BEFORE(a, b)     ((int)((unsigned)(a) - (unsigned)(b)) < 0)
#define PGSM_AT(serial)       ((unsigned)(serial) % PGSM_MAX_BEHIND)

/* A command buffer is done: on a thread of Metal's. */
static void pgsm_ended(pgsm_done_block *self, id commands)
{
	pgsm_device *d = self->device;
	if (PGSM_SEND(pgsm_uint, (id, SEL))(commands, PGSM_SEL("status")) == PGSM_STATUS_ERROR)
	{
		const id pool = pgsm_pool_new();
		pgsm_refuse_why(d, "the GPU gave up on a command buffer", pgsm_send(commands, "error"));
		pgsm_pool_drain(pool);
	}
	retro_atomic_store_release_int(&d->done[PGSM_AT(self->serial)], self->serial);
	retro_eventcount_notify(&d->ended);
}

/* Whether the GPU is done with command buffer @serial. (A later one in its
 * place: that was submitted once this one was done.) */
static int pgsm_is_done(pgsm_device *d, int serial)
{
	return !serial || !PGSM_BEFORE(retro_atomic_load_acquire_int(&d->done[PGSM_AT(serial)]), serial);
}

/* Until it is */
static void pgsm_wait(pgsm_device *d, int serial)
{
	while (!pgsm_is_done(d, serial))
	{
		const int key = retro_eventcount_prepare_wait(&d->ended);
		if (pgsm_is_done(d, serial))
		{
			retro_eventcount_cancel_wait(&d->ended);
			break;
		}
		retro_eventcount_commit_wait(&d->ended, key);
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkSemaphore *semaphore)
{
	pgsm_semaphore *s = (pgsm_semaphore*)calloc(1, sizeof(*s));
	const VkBaseInStructure *next;
	unsigned i;
	(void)device;
	(void)alloc;
	if (!s)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	for (next = (const VkBaseInStructure*)info->pNext; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO)
			s->initial = ((const VkSemaphoreTypeCreateInfo*)next)->initialValue;
	retro_atomic_int_init(&s->value, 0);
	for (i = 0; i < PGSM_MAX_BEHIND; i++)
		retro_atomic_int_init(&s->serials[i], 0);
	*semaphore = PGSM_HANDLE(VkSemaphore, s);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroySemaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_semaphore, semaphore));
}

/* The command buffer that brings @s to @value: 0, one that is done long
 * since (or none is needed); -1: none has been submitted. Values go up by
 * one or by more, and one that was left out is the next one's. */
static int pgsm_semaphore_serial(const pgsm_semaphore *s, uint64_t value)
{
	const int newest = retro_atomic_load_acquire_int(&((pgsm_semaphore*)s)->value);
	if (value <= s->initial)
		return 0;
	value -= s->initial;
	if (value > (unsigned)newest)
		return -1;
	if ((unsigned)newest - value >= PGSM_MAX_BEHIND - 1)
		return 0;
	return retro_atomic_load_acquire_int(&((pgsm_semaphore*)s)->serials[PGSM_AT(value)]);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_GetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	const pgsm_semaphore *s = PGSM_PTR(pgsm_semaphore, semaphore);
	uint64_t at = s->initial + (unsigned)retro_atomic_load_acquire_int(&((pgsm_semaphore*)s)->value);
	while (at > s->initial && !pgsm_is_done(d, pgsm_semaphore_serial(s, at)))
		at--;
	*value = at;
	return VK_SUCCESS;
}

/* (all of them; a timeout of zero asks, any other waits however long) */
static VKAPI_ATTR VkResult VKAPI_CALL pgsm_WaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	uint32_t i;
	for (i = 0; i < info->semaphoreCount; i++)
	{
		const int serial = pgsm_semaphore_serial(PGSM_PTR(pgsm_semaphore, info->pSemaphores[i]), info->pValues[i]);
		if (serial == -1)
			return VK_TIMEOUT;
		if (!timeout && !pgsm_is_done(d, serial))
			return VK_TIMEOUT;
		pgsm_wait(d, serial);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateFence(VkDevice device, const VkFenceCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkFence *fence)
{
	pgsm_fence *f = (pgsm_fence*)calloc(1, sizeof(*f));
	(void)device;
	(void)alloc;
	if (!f)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	f->signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
	*fence = PGSM_HANDLE(VkFence, f);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGSM_PTR(pgsm_fence, fence));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_ResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
	uint32_t i;
	(void)device;
	for (i = 0; i < count; i++)
		memset(PGSM_PTR(pgsm_fence, fences[i]), 0, sizeof(pgsm_fence));
	return VK_SUCCESS;
}

/* (all of them) */
static VKAPI_ATTR VkResult VKAPI_CALL pgsm_WaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all,
		uint64_t timeout)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	uint32_t i;
	(void)all;
	for (i = 0; i < count; i++)
	{
		pgsm_fence *f = PGSM_PTR(pgsm_fence, fences[i]);
		if (f->signaled)
			continue;
		if (!f->pending || (!timeout && !pgsm_is_done(d, f->serial)))
			return VK_TIMEOUT;
		pgsm_wait(d, f->serial);
		f->signaled = 1;
	}
	return VK_SUCCESS;
}

static void pgsm_commit(pgsm_device *d, pgsm_command_buffer *cb)
{
	pgsm_done_block block;
	/* (never 0 or -1, which say something else) */
	int serial = PGSM_NEXT(retro_atomic_load_relaxed_int(&d->submitted));
	while (!serial || serial == -1)
		serial = PGSM_NEXT(serial);
	/* (so many under way: the oldest first. The renderer's frames have a
	 * few.) */
	pgsm_wait(d, (int)((unsigned)serial - PGSM_MAX_BEHIND));
	block.isa = _NSConcreteStackBlock;
	block.flags = block.reserved = 0;
	block.call = pgsm_ended;
	block.size = &d->block_size;
	block.device = d;
	block.serial = serial;
	PGSM_SEND(void, (id, SEL, void*))(cb->commands, PGSM_SEL("addCompletedHandler:"), &block);
	pgsm_send(cb->commands, "commit");
	pgsm_release(d->last);
	d->last = cb->commands;
	cb->commands = NULL;
	retro_atomic_store_release_int(&d->submitted, serial);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, queue);
	uint32_t i, k;
	for (i = 0; i < count; i++)
	{
		/* (nothing to wait on: the one queue runs what it is given in the
		 * order it is given it) */
		for (k = 0; k < submits[i].commandBufferInfoCount; k++)
		{
			pgsm_command_buffer *cb = PGSM_PTR(pgsm_command_buffer, submits[i].pCommandBufferInfos[k].commandBuffer);
			if (cb->commands)
				pgsm_commit(d, cb);
		}
		for (k = 0; k < submits[i].signalSemaphoreInfoCount; k++)
		{
			pgsm_semaphore *s = PGSM_PTR(pgsm_semaphore, submits[i].pSignalSemaphoreInfos[k].semaphore);
			const uint64_t value = submits[i].pSignalSemaphoreInfos[k].value - s->initial;
			unsigned at = (unsigned)retro_atomic_load_relaxed_int(&s->value);
			/* (a binary one, or a value it has) */
			if (submits[i].pSignalSemaphoreInfos[k].value <= s->initial + at)
				continue;
			if (value - at > PGSM_MAX_BEHIND)
				at = (unsigned)value - PGSM_MAX_BEHIND;
			while (at != (unsigned)value)
			{
				at++;
				retro_atomic_store_release_int(&s->serials[PGSM_AT(at)], retro_atomic_load_relaxed_int(&d->submitted));
			}
			retro_atomic_store_release_int(&s->value, (int)at);
		}
	}
	if (fence)
	{
		pgsm_fence *f = PGSM_PTR(pgsm_fence, fence);
		f->serial = retro_atomic_load_relaxed_int(&d->submitted);
		f->pending = 1;
		f->signaled = 0;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_DeviceWaitIdle(VkDevice device)
{
	pgsm_device *d = PGSM_PTR(pgsm_device, device);
	const int newest = retro_atomic_load_acquire_int(&d->submitted);
	int i;
	for (i = PGSM_MAX_BEHIND - 1; i >= 0; i--)
	{
		const int serial = (int)((unsigned)newest - (unsigned)i);
		if (newest && serial && serial != -1 && !PGSM_BEFORE(serial, 1))
			pgsm_wait(d, serial);
	}
	return VK_SUCCESS;
}

/* ---- the device ---- */

/* (pgs_metal_vk_close's to do) */
static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
	(void)instance;
	(void)alloc;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc,
		VkInstance *instance)
{
	(void)info;
	(void)alloc;
	*instance = (VkInstance)pgsm_dev;
	return pgsm_dev ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
		VkExtensionProperties *props)
{
	(void)layer;
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumerateInstanceLayerProperties(uint32_t *count, VkLayerProperties *props)
{
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumerateDeviceLayerProperties(VkPhysicalDevice gpu, uint32_t *count,
		VkLayerProperties *props)
{
	(void)gpu;
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
	(void)family;
	(void)index;
	/* (the one queue is the device: both are the frontend's) */
	*queue = (VkQueue)device;
}

void pgsm_close(void)
{
	pgsm_device *d = pgsm_dev;
	if (!d)
		return;
	if (d->last)
	{
		pgsm_DeviceWaitIdle((VkDevice)d);
		/* (Metal's thread is through with this file too, then) */
		pgsm_send(d->last, "waitUntilCompleted");
	}
	pgsm_release(d->last);
	pgsm_release(d->blank[0]);
	pgsm_release(d->blank[1]);
	pgsm_release(d->queue);
	pgsm_release(d->dev);
	if (d->ready)
		retro_eventcount_free(&d->ended);
	free(d);
	pgsm_dev = NULL;
}

/* Whether the GPU has what the renderer's shaders need: the functions of
 * SIMD groups, and 32 lanes in one. */
static int pgsm_has_simd(id dev)
{
	/* (for the tests: on a GPU that does not say it has them) */
	const char *env = getenv("LRPS2_PGS_METAL_ANY_GPU");
	if (!pgsm_responds(dev, "supportsFamily:"))
		return 0;
	return (env && atoi(env)) || PGSM_SEND(BOOL, (id, SEL, long))(dev, PGSM_SEL("supportsFamily:"), PGSM_FAMILY_APPLE7) != 0;
}

int pgsm_open(void *device, void *queue)
{
	static const char *const stages[3] = { "Vertex", "Fragment", "" };
	pgsm_device *d;
	id pool, name;
	const char *text;
	unsigned i;
	pgsm_close();
	if (!device || !queue)
		return 0;
	if (!pgsm_has_simd((id)device))
	{
		pgs_log(2, "Metal: paraLLEl-GS needs an Apple GPU of the A14's or M1's family, or later.\n");
		return 0;
	}
	d = (pgsm_device*)calloc(1, sizeof(*d));
	if (!d)
		return 0;
	pgsm_dev = d;
	for (i = 0; i < 4; i++)
		retro_atomic_int_init(&d->counts[i], 0);
	retro_atomic_int_init(&d->submitted, 0);
	for (i = 0; i < PGSM_MAX_BEHIND; i++)
		retro_atomic_int_init(&d->done[i], 0);
	d->block_size.size = sizeof(pgsm_done_block);
	d->dev = pgsm_retain((id)device);
	d->queue = pgsm_retain((id)queue);
	d->ready = retro_eventcount_init(&d->ended) != 0;
	for (i = 0; i < 2; i++)
		d->blank[i] = pgsm_texture(d, pgsm_format(VK_FORMAT_R8G8B8A8_UNORM, NULL), (int)i, 1, 1, 1, 1, PGSM_USAGE_READ);
	if (!d->ready || !d->blank[0] || !d->blank[1])
	{
		pgsm_close();
		return 0;
	}
	for (i = 0; i < 3; i++)
	{
		char name[64];
		sprintf(name, "set%sBuffer:offset:atIndex:", stages[i]);
		d->sel.buffer[i] = PGSM_SEL(name);
		sprintf(name, "set%sBufferOffset:atIndex:", stages[i]);
		d->sel.offset[i] = PGSM_SEL(name);
		sprintf(name, "set%sTexture:atIndex:", stages[i]);
		d->sel.texture[i] = PGSM_SEL(name);
		sprintf(name, "set%sSamplerState:atIndex:", stages[i]);
		d->sel.sampler[i] = PGSM_SEL(name);
		sprintf(name, "set%sBytes:length:atIndex:", stages[i]);
		d->sel.bytes[i] = PGSM_SEL(name);
	}
	d->sel.compute_state      = PGSM_SEL("setComputePipelineState:");
	d->sel.dispatch           = PGSM_SEL("dispatchThreadgroups:threadsPerThreadgroup:");
	d->sel.dispatch_indirect  = PGSM_SEL("dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:");
	d->sel.barrier            = PGSM_SEL("memoryBarrierWithScope:");
	d->sel.render_state       = PGSM_SEL("setRenderPipelineState:");
	d->sel.viewport           = PGSM_SEL("setViewport:");
	d->sel.scissor            = PGSM_SEL("setScissorRect:");
	d->sel.blend              = PGSM_SEL("setBlendColorRed:green:blue:alpha:");
	d->sel.cull               = PGSM_SEL("setCullMode:");
	d->sel.winding            = PGSM_SEL("setFrontFacingWinding:");
	d->sel.draw               = PGSM_SEL("drawPrimitives:vertexStart:vertexCount:");
	d->sel.draw_instances     = PGSM_SEL("drawPrimitives:vertexStart:vertexCount:instanceCount:");
	d->unified = PGSM_SEND(BOOL, (id, SEL))(d->dev, PGSM_SEL("hasUnifiedMemory")) != 0;
	d->most_bytes = PGSM_SEND(pgsm_uint, (id, SEL))(d->dev, PGSM_SEL("maxBufferLength"));
	/* (an iPhone says it from iOS 16 on) */
	d->memory = pgsm_responds(d->dev, "recommendedMaxWorkingSetSize") ? pgsm_get_64(d->dev, "recommendedMaxWorkingSetSize") : 0;
	if (!d->memory)
		d->memory = (VkDeviceSize)1 << 31;
	pool = pgsm_pool_new();
	name = pgsm_send(d->dev, "name");
	text = name ? PGSM_SEND(const char*, (id, SEL))(name, PGSM_SEL("UTF8String")) : NULL;
	strncpy(d->name, text ? text : "Metal", sizeof(d->name) - 1);
	pgsm_pool_drain(pool);
	return 1;
}

/* ---- what the instance and the physical device answer ---- */

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumerateInstanceVersion(uint32_t *version)
{
	*version = VK_API_VERSION_1_1;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumeratePhysicalDevices(VkInstance instance, uint32_t *count, VkPhysicalDevice *gpus)
{
	if (gpus && *count)
		gpus[0] = (VkPhysicalDevice)instance;
	else if (gpus)
		return VK_INCOMPLETE;
	*count = 1;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties *props)
{
	const pgsm_device *d = PGSM_PTR(pgsm_device, gpu);
	memset(props, 0, sizeof(*props));
	props->apiVersion = VK_API_VERSION_1_1;
	props->driverVersion = 1;
	props->deviceType = d->unified ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
	strcpy(props->deviceName, d->name);
	memcpy(props->pipelineCacheUUID, "paraLLEl-GS  MTL", 16);
	props->limits.maxImageDimension2D = 16384;
	props->limits.maxImageArrayLayers = 2048;
	props->limits.maxUniformBufferRange = 65536;
	props->limits.maxTexelBufferElements = 1u << 27;
	props->limits.maxStorageBufferRange = d->most_bytes < 0x80000000u ? (uint32_t)d->most_bytes : 0x80000000u;
	/* (Metal's own number, and what the renderer asks for at least) */
	props->limits.maxComputeSharedMemorySize = (uint32_t)PGSM_SEND(pgsm_uint, (id, SEL))(d->dev, PGSM_SEL("maxThreadgroupMemoryLength"));
	props->limits.maxPushConstantsSize = PGSM_MAX_PUSH_BYTES;
	props->limits.maxBoundDescriptorSets = PGSM_MAX_SETS;
	props->limits.maxColorAttachments = 8;
	props->limits.maxComputeWorkGroupCount[0] = props->limits.maxComputeWorkGroupCount[1]
		= props->limits.maxComputeWorkGroupCount[2] = 65535;
	/* (1024 is what Metal has; a kernel of many registers may have fewer) */
	props->limits.maxComputeWorkGroupInvocations = 512;
	props->limits.maxComputeWorkGroupSize[0] = props->limits.maxComputeWorkGroupSize[1]
		= props->limits.maxComputeWorkGroupSize[2] = 512;
	props->limits.maxViewports = 1;
	props->limits.maxViewportDimensions[0] = props->limits.maxViewportDimensions[1] = 16384;
	props->limits.maxFramebufferWidth = props->limits.maxFramebufferHeight = 16384;
	props->limits.maxFramebufferLayers = 1;
	props->limits.minMemoryMapAlignment = 64;
	props->limits.minTexelBufferOffsetAlignment = 16;
	props->limits.minUniformBufferOffsetAlignment = 256;
	props->limits.minStorageBufferOffsetAlignment = 16;
	props->limits.optimalBufferCopyOffsetAlignment = 256;
	props->limits.optimalBufferCopyRowPitchAlignment = 256;
	props->limits.nonCoherentAtomSize = 64;
	props->limits.bufferImageGranularity = 1;
	props->limits.framebufferColorSampleCounts = props->limits.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
	props->limits.maxSamplerAnisotropy = 1.0f;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *props)
{
	VkBaseOutStructure *next;
	pgsm_GetPhysicalDeviceProperties(gpu, &props->properties);
	for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES)
		{
			VkPhysicalDeviceSubgroupProperties *s = (VkPhysicalDeviceSubgroupProperties*)next;
			s->subgroupSize = PGSM_SIMD_LANES;
			s->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
			s->supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT
				| VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
			s->quadOperationsInAllStages = VK_FALSE;
		}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceFeatures(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures *features)
{
	(void)gpu;
	memset(features, 0, sizeof(*features));
	features->vertexPipelineStoresAndAtomics = VK_TRUE;
	features->fragmentStoresAndAtomics = VK_TRUE;
	features->shaderStorageImageExtendedFormats = VK_TRUE;
	features->shaderStorageImageWriteWithoutFormat = VK_TRUE;
	features->shaderSampledImageArrayDynamicIndexing = VK_TRUE;
	features->shaderInt64 = VK_TRUE;
	features->shaderInt16 = VK_TRUE;
}

/* (no descriptor indexing: a shader has as many textures as its pass, each
 * at a place of its own; and no buffer addresses) */
static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceFeatures2(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures2 *features)
{
	VkBaseOutStructure *next;
	pgsm_GetPhysicalDeviceFeatures(gpu, &features->features);
	for (next = (VkBaseOutStructure*)features->pNext; next; next = next->pNext)
		switch ((int)next->sType)
		{
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
				((VkPhysicalDevice16BitStorageFeatures*)next)->storageBuffer16BitAccess = VK_TRUE;
				break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES:
				((VkPhysicalDevice8BitStorageFeatures*)next)->storageBuffer8BitAccess = VK_TRUE;
				break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
				((VkPhysicalDeviceTimelineSemaphoreFeatures*)next)->timelineSemaphore = VK_TRUE;
				break;
			case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
				((VkPhysicalDeviceSynchronization2Features*)next)->synchronization2 = VK_TRUE;
				break;
			default:
				break;
		}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice gpu,
		VkPhysicalDeviceMemoryProperties2 *props)
{
	const pgsm_device *d = PGSM_PTR(pgsm_device, gpu);
	VkBaseOutStructure *next;
	pgsm_GetPhysicalDeviceMemoryProperties(gpu, &props->memoryProperties);
	for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
		{
			VkPhysicalDeviceMemoryBudgetPropertiesEXT *budget = (VkPhysicalDeviceMemoryBudgetPropertiesEXT*)next;
			uint32_t i;
			for (i = 0; i < props->memoryProperties.memoryHeapCount; i++)
			{
				budget->heapBudget[i] = d->memory;
				budget->heapUsage[i] = PGSM_SEND(pgsm_uint, (id, SEL))(d->dev, PGSM_SEL("currentAllocatedSize"));
			}
		}
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice gpu, uint32_t *count,
		VkQueueFamilyProperties *props)
{
	(void)gpu;
	if (props && *count)
	{
		memset(&props[0], 0, sizeof(props[0]));
		props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
		props[0].queueCount = 1;
		props[0].minImageTransferGranularity.width = props[0].minImageTransferGranularity.height
			= props[0].minImageTransferGranularity.depth = 1;
	}
	*count = 1;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice gpu, uint32_t *count,
		VkQueueFamilyProperties2 *props)
{
	pgsm_GetPhysicalDeviceQueueFamilyProperties(gpu, count, props ? &props->queueFamilyProperties : NULL);
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceFormatProperties(VkPhysicalDevice gpu, VkFormat format,
		VkFormatProperties *props)
{
	(void)gpu;
	memset(props, 0, sizeof(*props));
	if (!pgsm_format(format, NULL))
		return;
	props->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT
		| VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if (format == VK_FORMAT_R8G8B8A8_UNORM)
		props->optimalTilingFeatures |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
			| VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	else if (format != VK_FORMAT_R32G32_UINT)
		props->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice gpu, VkFormat format,
		VkFormatProperties2 *props)
{
	pgsm_GetPhysicalDeviceFormatProperties(gpu, format, &props->formatProperties);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice gpu, VkFormat format,
		VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *props)
{
	(void)gpu;
	(void)format;
	(void)type;
	(void)tiling;
	(void)usage;
	(void)flags;
	(void)props;
	return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

static VKAPI_ATTR void VKAPI_CALL pgsm_GetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice gpu, VkFormat format,
		VkImageType type, VkSampleCountFlagBits samples, VkImageUsageFlags usage, VkImageTiling tiling, uint32_t *count,
		VkSparseImageFormatProperties *props)
{
	(void)gpu;
	(void)format;
	(void)type;
	(void)samples;
	(void)usage;
	(void)tiling;
	(void)props;
	*count = 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer,
		uint32_t *count, VkExtensionProperties *props)
{
	static const char *const names[] = { VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
		VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_8BIT_STORAGE_EXTENSION_NAME, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME };
	const uint32_t have = (uint32_t)(sizeof(names) / sizeof(names[0]));
	uint32_t i;
	(void)gpu;
	(void)layer;
	if (props)
	{
		if (*count > have)
			*count = have;
		for (i = 0; i < *count; i++)
		{
			memset(&props[i], 0, sizeof(props[i]));
			strcpy(props[i].extensionName, names[i]);
			props[i].specVersion = 1;
		}
		return *count < have ? VK_INCOMPLETE : VK_SUCCESS;
	}
	*count = have;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgsm_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
		const VkAllocationCallbacks *alloc, VkDevice *device)
{
	/* (the one there is: the frontend's) */
	(void)info;
	(void)alloc;
	*device = (VkDevice)gpu;
	return VK_SUCCESS;
}

void *pgsm_image_texture(VkImage image)
{
	return (void*)PGSM_PTR(pgsm_image, image)->texture;
}

/* ---- by name ---- */

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pgsm_GetDeviceProcAddr(VkDevice device, const char *name);

static const struct { const char *name; PFN_vkVoidFunction function; } pgsm_functions[] = {
#define PGSM_FUNCTION(name) { "vk" #name, (PFN_vkVoidFunction)pgsm_##name }
	PGSM_FUNCTION(AllocateCommandBuffers),
	PGSM_FUNCTION(AllocateDescriptorSets),
	PGSM_FUNCTION(AllocateMemory),
	PGSM_FUNCTION(BeginCommandBuffer),
	PGSM_FUNCTION(BindBufferMemory),
	PGSM_FUNCTION(BindImageMemory),
	PGSM_FUNCTION(CmdBeginRenderPass),
	PGSM_FUNCTION(CmdBindDescriptorSets),
	PGSM_FUNCTION(CmdBindPipeline),
	PGSM_FUNCTION(CmdCopyBuffer),
	PGSM_FUNCTION(CmdCopyBufferToImage),
	PGSM_FUNCTION(CmdCopyImage),
	PGSM_FUNCTION(CmdDispatch),
	PGSM_FUNCTION(CmdDispatchIndirect),
	PGSM_FUNCTION(CmdDraw),
	PGSM_FUNCTION(CmdEndRenderPass),
	PGSM_FUNCTION(CmdFillBuffer),
	PGSM_FUNCTION(CmdPipelineBarrier2),
	PGSM_FUNCTION(CmdPushConstants),
	PGSM_FUNCTION(CmdSetBlendConstants),
	PGSM_FUNCTION(CmdSetScissor),
	PGSM_FUNCTION(CmdSetViewport),
	PGSM_FUNCTION(CreateBuffer),
	PGSM_FUNCTION(CreateBufferView),
	PGSM_FUNCTION(CreateCommandPool),
	PGSM_FUNCTION(CreateComputePipelines),
	PGSM_FUNCTION(CreateDescriptorPool),
	PGSM_FUNCTION(CreateDescriptorSetLayout),
	PGSM_FUNCTION(CreateDescriptorUpdateTemplate),
	PGSM_FUNCTION(CreateDevice),
	PGSM_FUNCTION(CreateFence),
	PGSM_FUNCTION(CreateFramebuffer),
	PGSM_FUNCTION(CreateGraphicsPipelines),
	PGSM_FUNCTION(CreateImage),
	PGSM_FUNCTION(CreateImageView),
	PGSM_FUNCTION(CreateInstance),
	PGSM_FUNCTION(CreatePipelineCache),
	PGSM_FUNCTION(CreatePipelineLayout),
	PGSM_FUNCTION(CreateRenderPass2),
	PGSM_FUNCTION(CreateSampler),
	PGSM_FUNCTION(CreateSemaphore),
	PGSM_FUNCTION(CreateShaderModule),
	PGSM_FUNCTION(DestroyBuffer),
	PGSM_FUNCTION(DestroyBufferView),
	PGSM_FUNCTION(DestroyCommandPool),
	PGSM_FUNCTION(DestroyDescriptorPool),
	PGSM_FUNCTION(DestroyDescriptorSetLayout),
	PGSM_FUNCTION(DestroyDescriptorUpdateTemplate),
	PGSM_FUNCTION(DestroyDevice),
	PGSM_FUNCTION(DestroyFence),
	PGSM_FUNCTION(DestroyFramebuffer),
	PGSM_FUNCTION(DestroyImage),
	PGSM_FUNCTION(DestroyImageView),
	PGSM_FUNCTION(DestroyInstance),
	PGSM_FUNCTION(DestroyPipeline),
	PGSM_FUNCTION(DestroyPipelineCache),
	PGSM_FUNCTION(DestroyPipelineLayout),
	PGSM_FUNCTION(DestroyRenderPass),
	PGSM_FUNCTION(DestroySampler),
	PGSM_FUNCTION(DestroySemaphore),
	PGSM_FUNCTION(DestroyShaderModule),
	PGSM_FUNCTION(DeviceWaitIdle),
	PGSM_FUNCTION(EndCommandBuffer),
	PGSM_FUNCTION(EnumerateDeviceExtensionProperties),
	PGSM_FUNCTION(EnumerateDeviceLayerProperties),
	PGSM_FUNCTION(EnumerateInstanceExtensionProperties),
	PGSM_FUNCTION(EnumerateInstanceLayerProperties),
	PGSM_FUNCTION(EnumerateInstanceVersion),
	PGSM_FUNCTION(EnumeratePhysicalDevices),
	PGSM_FUNCTION(FlushMappedMemoryRanges),
	PGSM_FUNCTION(FreeCommandBuffers),
	PGSM_FUNCTION(FreeMemory),
	PGSM_FUNCTION(GetBufferMemoryRequirements2),
	PGSM_FUNCTION(GetDeviceProcAddr),
	PGSM_FUNCTION(GetDeviceQueue),
	PGSM_FUNCTION(GetImageMemoryRequirements),
	PGSM_FUNCTION(GetImageMemoryRequirements2),
	PGSM_FUNCTION(GetPhysicalDeviceFeatures),
	PGSM_FUNCTION(GetPhysicalDeviceFeatures2),
	PGSM_FUNCTION(GetPhysicalDeviceFormatProperties),
	PGSM_FUNCTION(GetPhysicalDeviceFormatProperties2),
	PGSM_FUNCTION(GetPhysicalDeviceImageFormatProperties),
	PGSM_FUNCTION(GetPhysicalDeviceMemoryProperties),
	PGSM_FUNCTION(GetPhysicalDeviceMemoryProperties2),
	PGSM_FUNCTION(GetPhysicalDeviceProperties),
	PGSM_FUNCTION(GetPhysicalDeviceProperties2),
	PGSM_FUNCTION(GetPhysicalDeviceQueueFamilyProperties),
	PGSM_FUNCTION(GetPhysicalDeviceQueueFamilyProperties2),
	PGSM_FUNCTION(GetPhysicalDeviceSparseImageFormatProperties),
	PGSM_FUNCTION(GetPipelineCacheData),
	PGSM_FUNCTION(GetSemaphoreCounterValue),
	PGSM_FUNCTION(MapMemory),
	PGSM_FUNCTION(QueueSubmit2),
	PGSM_FUNCTION(ResetCommandPool),
	PGSM_FUNCTION(ResetDescriptorPool),
	PGSM_FUNCTION(ResetFences),
	PGSM_FUNCTION(TrimCommandPool),
	PGSM_FUNCTION(UnmapMemory),
	PGSM_FUNCTION(UpdateDescriptorSetWithTemplate),
	PGSM_FUNCTION(UpdateDescriptorSets),
	PGSM_FUNCTION(WaitForFences),
	PGSM_FUNCTION(WaitSemaphores),
	{ "vkInvalidateMappedMemoryRanges", (PFN_vkVoidFunction)pgsm_FlushMappedMemoryRanges }
#undef PGSM_FUNCTION
};

PFN_vkVoidFunction VKAPI_CALL pgsm_get_instance_proc_addr(VkInstance instance, const char *name)
{
	size_t length = strlen(name);
	unsigned i;
	(void)instance;
	if (!strcmp(name, "vkGetInstanceProcAddr"))
		return (PFN_vkVoidFunction)pgsm_get_instance_proc_addr;
	/* (an extension's function goes by the core one's name) */
	if (length > 3 && !strcmp(name + length - 3, "KHR"))
		length -= 3;
	for (i = 0; i < sizeof(pgsm_functions) / sizeof(pgsm_functions[0]); i++)
		if (!strncmp(pgsm_functions[i].name, name, length) && !pgsm_functions[i].name[length])
			return pgsm_functions[i].function;
	return NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pgsm_GetDeviceProcAddr(VkDevice device, const char *name)
{
	(void)device;
	return pgsm_get_instance_proc_addr(VK_NULL_HANDLE, name);
}

#else
/* (not a unit with nothing in it) */
typedef int pgsm_not_here;
#endif
