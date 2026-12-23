/* SPDX-License-Identifier: LGPL-3.0+ */

/* The Vulkan calls paraLLEl-GS makes, on a D3D12 device: see
 * pgs_vk_d3d12.h. MSVC C89. */

#if defined(_WIN32) && defined(HAVE_D3D12) && defined(HAVE_PARALLEL_GS)

#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <encodings/rzstd.h>

#include "pgs_vk_d3d12.h"
#include "../gs/shaders/pgs_dxil_bank.h"
#include "../gs/shaders/pgs_dxil_read_only.h"
#include "../gs/shaders/pgs_dxil_analysis.inc"
#include "../Granite/util/logging.h"

/* --- capacity: fixed when the device is opened -------------------------- */

#define PGS12_HEAP_DESCRIPTORS (1u << 19) /* the shader-visible heap: every set's */
#define PGS12_MAX_FREE_RUNS 256
#define PGS12_MAX_BINDINGS 32             /* a set's (GRANITE_NUM_BINDINGS) */
#define PGS12_MAX_SETS 4                  /* (GRANITE_NUM_DESCRIPTOR_SETS) */
#define PGS12_MAX_PUSH_BYTES 128
#define PGS12_TRACKED_BUFFERS 1024        /* a command list's, a power of two */
#define PGS12_PLACEMENT 65536u            /* where D3D12 places a buffer in a heap */
#define PGS12_SMALL_PLACEMENT 4096u       /* and a small texture */
#define PGS12_TARGET_VIEWS 1024
#define PGS12_SAMPLER_DESCRIPTORS 2048    /* a sampler heap's most */
#define PGS12_SAMPLER_RUNS 128            /* different sets of samplers bound */
#define PGS12_MAX_SET_SAMPLERS 4
#define PGS12_MAX_SET_ROOTS 14            /* a set's buffers in the root signature */
#define PGS12_MAX_ROOT_WORDS 64           /* a root signature's most */
#define PGS12_MAX_BARRIERS 64             /* gathered before they are recorded */
#define PGS12_MAX_LISTS 32                /* in one ExecuteCommandLists call */
#define PGS12_NAME_LOCKS 64
/* a root signature's: the push constants, and each set's buffers, table and
 * samplers */
#define PGS12_MAX_ROOT_PARAMS (1 + PGS12_MAX_SETS * (PGS12_MAX_SET_ROOTS + 2))

/* (the registers the bank's modules are built with, pgs_dxil_conv.c) */
#define PGS12_PUSH_SPACE 30u
#define PGS12_ARRAY_ALIAS_SPACE 8u
/* (the bindings of the buffers read as SRVs, pgs_dxil_read_only.h) */
#define PGS12_READ_ONLY_WORK_LIST 0u
#define PGS12_READ_ONLY_HEURISTIC 20u

enum
{
	PGS12_MEMORY_DEVICE = 0,
	PGS12_MEMORY_HOST,
	PGS12_MEMORY_TEXTURES,
	PGS12_MEMORY_TARGETS,
	PGS12_MEMORY_UPLOAD, /* the last: only where there are GPU upload heaps */
	PGS12_MEMORY_TYPES
};

/* (newer than the headers some build with) */
#define PGS12_FEATURE_OPTIONS16 ((D3D12_FEATURE)45)
#define PGS12_HEAP_TYPE_GPU_UPLOAD ((D3D12_HEAP_TYPE)5)
typedef struct pgs12_options16
{
	BOOL dynamic_depth_bias;
	BOOL gpu_upload_heap;
} pgs12_options16;

/* Both read states a work list is in (pgs_dxil_read_only.h) */
#define PGS12_STATE_INDIRECT \
	((D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
#define PGS12_STATE_SAMPLED \
	((D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | \
	                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))

/* Methods that return a structure, whose C declarations differ from one
 * SDK to the next: called with the pointer the ABI has. */
typedef D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *pgs12_cpu_start_fn)(ID3D12DescriptorHeap *,
	D3D12_CPU_DESCRIPTOR_HANDLE *);
typedef D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *pgs12_gpu_start_fn)(ID3D12DescriptorHeap *,
	D3D12_GPU_DESCRIPTOR_HANDLE *);
typedef D3D12_RESOURCE_ALLOCATION_INFO *(STDMETHODCALLTYPE *pgs12_allocation_info_fn)(ID3D12Device *,
	D3D12_RESOURCE_ALLOCATION_INFO *, UINT, UINT, const D3D12_RESOURCE_DESC *);
typedef LUID *(STDMETHODCALLTYPE *pgs12_adapter_luid_fn)(ID3D12Device *, LUID *);

/* ID3D12PipelineLibrary, whose macros not every header has, by place */
typedef HRESULT (STDMETHODCALLTYPE *pgs12_library_store_fn)(IUnknown *, LPCWSTR, ID3D12PipelineState *);
typedef HRESULT (STDMETHODCALLTYPE *pgs12_library_load_fn)(IUnknown *, LPCWSTR, const void *, REFIID, void **);
typedef SIZE_T (STDMETHODCALLTYPE *pgs12_library_size_fn)(IUnknown *);
typedef HRESULT (STDMETHODCALLTYPE *pgs12_library_serialize_fn)(IUnknown *, void *, SIZE_T);
typedef void (*pgs12_method)(void);
#define PGS12_METHOD(obj, slot) ((pgs12_method)(*(FARPROC **)(obj))[slot])
#define PGS12_SLOT_LIBRARY_STORE 8
#define PGS12_SLOT_LIBRARY_LOAD_GRAPHICS 9
#define PGS12_SLOT_LIBRARY_LOAD_COMPUTE 10
#define PGS12_SLOT_LIBRARY_SIZE 11
#define PGS12_SLOT_LIBRARY_SERIALIZE 12

#define PGS12_GUID(name, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
	static const GUID name = { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
PGS12_GUID(pgs12_iid_resource, 0x696442be, 0xa72e, 0x4059, 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad);
PGS12_GUID(pgs12_iid_heap, 0x6b3b2502, 0x6e51, 0x45b3, 0x90, 0xee, 0x98, 0x84, 0x26, 0x5e, 0x8d, 0xf3);
PGS12_GUID(pgs12_iid_descriptor_heap, 0x8efb471d, 0x616c, 0x4f49, 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51);
PGS12_GUID(pgs12_iid_list, 0x5b160d0f, 0xac1b, 0x4185, 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55);
PGS12_GUID(pgs12_iid_root_signature, 0xc54a6b66, 0x72df, 0x4ee8, 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14);
PGS12_GUID(pgs12_iid_pipeline_state, 0x765a30f3, 0xf624, 0x4c6f, 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45);
PGS12_GUID(pgs12_iid_fence, 0x0a753dcf, 0xc4d8, 0x4b91, 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76);
PGS12_GUID(pgs12_iid_allocator, 0x6102dee4, 0xaf59, 0x4b09, 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24);
PGS12_GUID(pgs12_iid_device1, 0x77acce80, 0x638e, 0x4e65, 0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e);
PGS12_GUID(pgs12_iid_pipeline_library, 0xc64226a8, 0x9201, 0x46af, 0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f);
PGS12_GUID(pgs12_iid_signature, 0xc36a797c, 0xec80, 0x4f0a, 0x89, 0x85, 0xa7, 0xb2, 0x47, 0x50, 0x82, 0xd1);
PGS12_GUID(pgs12_iid_factory4, 0x1bc6ea02, 0xef36, 0x464f, 0xbf, 0x0c, 0x21, 0xca, 0x39, 0xe5, 0x16, 0x8a);
PGS12_GUID(pgs12_iid_adapter3, 0x645967a4, 0x1392, 0x4310, 0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd);

/* --- the objects --------------------------------------------------------- */

typedef struct pgs12_memory
{
	ID3D12Heap *heap;
	ID3D12Resource *whole; /* host memory: a buffer over all of it, to map it through */
	uint8_t *mapped;
	UINT64 size;
} pgs12_memory;

typedef struct pgs12_buffer
{
	ID3D12Resource *res;
	UINT64 va;
	UINT64 size;  /* as Vulkan was told */
	UINT64 width; /* the resource's: whole 256 bytes */
	VkBufferUsageFlags usage;
	int fresh; /* not used yet: its memory may have been another resource's */
} pgs12_buffer;

typedef struct pgs12_buffer_view
{
	pgs12_buffer *buffer;
	DXGI_FORMAT format;
	unsigned texel_bytes;
	UINT64 offset, range;
} pgs12_buffer_view;

typedef struct pgs12_image
{
	ID3D12Resource *res;
	D3D12_RESOURCE_DESC desc;
	VkImageUsageFlags usage;
	uint32_t levels, layers;
	/* The state the last thing recorded leaves it in: where a barrier from
	 * VK_IMAGE_LAYOUT_UNDEFINED starts. */
	D3D12_RESOURCE_STATES state;
	int fresh; /* not used yet: its memory was another resource's */
} pgs12_image;

typedef struct pgs12_image_view
{
	pgs12_image *image;
	DXGI_FORMAT format;
	int is_array;
	uint32_t base_level, levels, base_layer, layers;
	int target; /* its render target view, or -1 */
} pgs12_image_view;

typedef struct pgs12_sampler
{
	D3D12_SAMPLER_DESC desc;
} pgs12_sampler;

/* (paraLLEl-GS's passes: one colour attachment, no depth) */
typedef struct pgs12_render_pass
{
	DXGI_FORMAT format;
	VkAttachmentLoadOp load;
} pgs12_render_pass;

typedef struct pgs12_framebuffer
{
	pgs12_image_view *view;
	uint32_t width, height;
} pgs12_framebuffer;

typedef struct pgs12_set_binding
{
	uint8_t used;
	uint8_t type;          /* VkDescriptorType */
	uint8_t has_sampler;
	uint8_t sampler_slot;
	int8_t root;           /* a buffer's place among the set's in the root
	                        * signature, or -1: in the table */
	int8_t root_srv;       /* a storage buffer's as an SRV, or -1 */
	uint32_t count;
	uint32_t slot;         /* its first descriptor in the table; a storage
	                        * buffer's SRVs follow its UAVs */
} pgs12_set_binding;

typedef struct pgs12_set_layout
{
	pgs12_set_binding bindings[PGS12_MAX_BINDINGS];
	uint32_t table_count;
	uint32_t sampler_count;
	uint32_t root_count;
	uint8_t root_types[PGS12_MAX_SET_ROOTS]; /* D3D12_ROOT_PARAMETER_TYPE */
	uint8_t root_registers[PGS12_MAX_SET_ROOTS];
} pgs12_set_layout;

typedef struct pgs12_pipeline_layout
{
	ID3D12RootSignature *root;
	unsigned set_count;
	unsigned push_words;
	int8_t param_push;
	int8_t param_table[PGS12_MAX_SETS];
	int8_t param_samplers[PGS12_MAX_SETS];
	int8_t param_roots[PGS12_MAX_SETS]; /* the set's first, the others after */
	uint64_t key; /* of the root signature, for the pipeline cache */
} pgs12_pipeline_layout;

typedef struct pgs12_pipeline
{
	ID3D12PipelineState *state;
	const pgs12_pipeline_layout *layout;
	float blend_constants[4];
	/* the storage buffer it reads as an SRV (pgs_dxil_read_only.h), or -1 */
	int8_t read_only_set, read_only_binding;
} pgs12_pipeline;

/* a buffer a set needs in a state before what reads the set runs */
typedef struct pgs12_set_need
{
	pgs12_buffer *buffer;
	D3D12_RESOURCE_STATES state;
	uint32_t binding;
} pgs12_set_need;

typedef struct pgs12_set
{
	const pgs12_set_layout *layout;
	uint32_t base;     /* its first descriptor in the heap */
	int sampler_run;   /* its samplers' place in the sampler heap, or -1 */
	unsigned num_needs;
	pgs12_set_need needs[PGS12_MAX_BINDINGS];
	const pgs12_sampler *samplers[PGS12_MAX_SET_SAMPLERS];
	D3D12_GPU_VIRTUAL_ADDRESS roots[PGS12_MAX_SET_ROOTS];
} pgs12_set;

typedef struct pgs12_pool
{
	uint32_t base, capacity, used;
	pgs12_set *sets;
	unsigned max_sets, num_sets;
} pgs12_pool;

typedef struct pgs12_template
{
	unsigned count;
	VkDescriptorUpdateTemplateEntry entries[1]; /* (@count of them) */
} pgs12_template;

typedef struct pgs12_command_buffer
{
	struct pgs12_command_buffer *next; /* the pool's */
	ID3D12CommandAllocator *allocator;
	ID3D12GraphicsCommandList *list;
	int idle; /* freed: the pool's to hand out again */
	/* what is bound, for graphics [0] and for compute [1] */
	struct
	{
		const pgs12_pipeline *pipeline;
		const pgs12_pipeline_layout *root_set; /* the root signature the list has */
		pgs12_set *sets[PGS12_MAX_SETS];
		uint32_t dirty_sets;
		int push_dirty, pipeline_dirty;
		/* the states of what is bound were seen to at this serial */
		uint32_t needs_serial;
	} bound[2];
	uint32_t push[PGS12_MAX_PUSH_BYTES / 4];
	/* barriers gathered since the last command, and whether one of them is
	 * every UAV's */
	D3D12_RESOURCE_BARRIER barriers[PGS12_MAX_BARRIERS];
	unsigned num_barriers;
	int uav_barrier;
	/* the buffer pgs12_buffer_op's state is set for, until a draw or a
	 * dispatch sets its own */
	const pgs12_buffer *ops_buffer;
	/* counts up when a buffer changes state for anything but a draw or a
	 * dispatch's sets */
	uint32_t serial;
	/* The state each buffer the list has used is in, and the one it took it
	 * up in; @order the places used, in order. */
	uint32_t generation;
	uint32_t command; /* a count of draws and dispatches */
	unsigned num_tracked;
	struct
	{
		pgs12_buffer *buffer;
		uint32_t generation;
		uint32_t command;
		D3D12_RESOURCE_STATES first, state;
	} tracked[PGS12_TRACKED_BUFFERS];
	uint16_t order[PGS12_TRACKED_BUFFERS];
} pgs12_command_buffer;

typedef struct pgs12_command_pool
{
	pgs12_command_buffer *buffers; /* all it made */
} pgs12_command_pool;

typedef struct pgs12_semaphore
{
	ID3D12Fence *fence; /* a timeline; NULL: a binary one, which one queue has no use for */
} pgs12_semaphore;

typedef struct pgs12_fence
{
	UINT64 value; /* of the device's fence; 0: not submitted */
	int signalled;
} pgs12_fence;

typedef struct pgs12_pipeline_cache
{
	IUnknown *library;
	const uint8_t *given; /* lent */
	size_t given_size;
	retro_atomic_int_t stored; /* the pipelines this session added */
	/* D3D12 takes no two loads of one name at a time: a flag for each
	 * 64th of the names, and a thread that finds it taken compiles */
	retro_atomic_int_t locks[PGS12_NAME_LOCKS];
} pgs12_pipeline_cache;

typedef struct pgs12_device
{
	ID3D12Device *dev;
	ID3D12CommandQueue *queue;
	ID3D12Fence *fence;
	UINT64 submitted;
	IDXGIAdapter3 *adapter;
	UINT64 local_memory, shared_memory;
	int uma;

	uint8_t *bank; /* the DXIL bank, decoded */

	/* What the waves are: one size (wave_class the bank's builds for it), or
	 * several, asked for with Shader Model 6.6's WaveSize */
	uint32_t wave_min, wave_max;
	unsigned wave_class;
	int native_16bit;
	int upload_heap; /* the CPU writes the GPU's own memory (resizable BAR) */

	ID3D12DescriptorHeap *heap;
	SIZE_T heap_cpu;
	UINT64 heap_gpu;
	UINT heap_step;
	uint32_t heap_used;
	struct
	{
		uint32_t base, count;
	} free_runs[PGS12_MAX_FREE_RUNS];
	unsigned num_free_runs;

	ID3D12DescriptorHeap *targets;
	SIZE_T targets_cpu;
	UINT targets_step;
	uint32_t targets_used, num_free_targets;
	uint16_t free_targets[PGS12_TARGET_VIEWS];

	/* the sampler heap: a run of it for each different set of samplers */
	ID3D12DescriptorHeap *sampler_heap;
	SIZE_T sampler_cpu;
	UINT64 sampler_gpu;
	UINT sampler_step;
	uint32_t samplers_used;
	struct
	{
		const pgs12_sampler *samplers[PGS12_MAX_SET_SAMPLERS];
		uint16_t base, count;
	} sampler_runs[PGS12_SAMPLER_RUNS];
	unsigned num_sampler_runs;

	ID3D12CommandSignature *dispatch_signature;
	/* fills, and copies within a buffer */
	/* version 1.1's, or NULL: a runtime or a driver without it */
	PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE serialize_root;
	ID3D12RootSignature *ops_root;
	ID3D12PipelineState *ops_pipeline;

	D3D12_RESOURCE_STATES present_state;
	VkPhysicalDeviceProperties props;
	retro_atomic_int_t counts[4];
} pgs12_device;

static pgs12_device *pgs12_dev;

#define PGS12_PTR(type, handle) ((type *)(uintptr_t)(handle))
#define PGS12_HANDLE(type, pointer) ((type)(uintptr_t)(pointer))

static void pgs12_refuse(const char *what)
{
	if (pgs12_dev)
		retro_atomic_fetch_add_int(&pgs12_dev->counts[0], 1);
	pgs_log(3, "D3D12: %s.\n", what);
}

void pgs12_counts(unsigned counts[4])
{
	unsigned i;
	for (i = 0; i < 4; i++)
		counts[i] = pgs12_dev ? (unsigned)retro_atomic_load_acquire_int(&pgs12_dev->counts[i]) : 0;
}

static void pgs12_release(void *object)
{
	if (object)
		IUnknown_Release((IUnknown *)object);
}

static D3D12_CPU_DESCRIPTOR_HANDLE pgs12_cpu_at(const pgs12_device *d, uint32_t index)
{
	D3D12_CPU_DESCRIPTOR_HANDLE h;
	h.ptr = d->heap_cpu + (SIZE_T)index * d->heap_step;
	return h;
}

static D3D12_CPU_DESCRIPTOR_HANDLE pgs12_target_at(const pgs12_device *d, int slot)
{
	D3D12_CPU_DESCRIPTOR_HANDLE h;
	h.ptr = d->targets_cpu + (SIZE_T)slot * d->targets_step;
	return h;
}

/* --- memory --------------------------------------------------------------- */

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu,
	VkPhysicalDeviceMemoryProperties *props)
{
	const pgs12_device *d = PGS12_PTR(pgs12_device, gpu);
	unsigned i;
	memset(props, 0, sizeof(*props));
	props->memoryTypeCount = PGS12_MEMORY_TYPES - !d->upload_heap;
	for (i = 0; i < props->memoryTypeCount; i++)
		props->memoryTypes[i].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	props->memoryTypes[PGS12_MEMORY_HOST].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	if (d->uma)
		/* (one memory: the CPU's buffer is the GPU's) */
		props->memoryTypes[PGS12_MEMORY_HOST].propertyFlags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	else
		props->memoryTypes[PGS12_MEMORY_HOST].heapIndex = 1;
	/* (written in order and never read by the CPU, which is what is asked of
	 * it: not cached) */
	if (d->upload_heap)
		props->memoryTypes[PGS12_MEMORY_UPLOAD].propertyFlags |= VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
			VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	props->memoryHeapCount = d->uma ? 1 : 2;
	props->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
	props->memoryHeaps[0].size = d->local_memory;
	props->memoryHeaps[1].size = d->uma ? 0 : d->shared_memory;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice gpu,
	VkPhysicalDeviceMemoryProperties2 *props)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, gpu);
	VkBaseOutStructure *next;
	pgs12_GetPhysicalDeviceMemoryProperties(gpu, &props->memoryProperties);
	for (next = (VkBaseOutStructure *)props->pNext; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
		{
			VkPhysicalDeviceMemoryBudgetPropertiesEXT *budget = (VkPhysicalDeviceMemoryBudgetPropertiesEXT *)next;
			uint32_t i;
			for (i = 0; i < props->memoryProperties.memoryHeapCount; i++)
			{
				DXGI_QUERY_VIDEO_MEMORY_INFO info;
				budget->heapBudget[i] = props->memoryProperties.memoryHeaps[i].size / 4 * 3;
				budget->heapUsage[i] = 0;
				if (d->adapter && SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(d->adapter, 0,
						i ? DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL : DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget)
				{
					budget->heapBudget[i] = info.Budget;
					budget->heapUsage[i] = info.CurrentUsage;
				}
			}
		}
}

static VKAPI_ATTR void VKAPI_CALL pgs12_FreeMemory(VkDevice device, VkDeviceMemory memory,
	const VkAllocationCallbacks *alloc)
{
	pgs12_memory *m = PGS12_PTR(pgs12_memory, memory);
	(void)device;
	(void)alloc;
	if (!m)
		return;
	if (m->mapped)
		ID3D12Resource_Unmap(m->whole, 0, NULL);
	pgs12_release(m->whole);
	pgs12_release(m->heap);
	free(m);
}

static void pgs12_buffer_desc(D3D12_RESOURCE_DESC *desc, UINT64 width, int unordered)
{
	memset(desc, 0, sizeof(*desc));
	desc->Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc->Width = width;
	desc->Height = 1;
	desc->DepthOrArraySize = 1;
	desc->MipLevels = 1;
	desc->SampleDesc.Count = 1;
	desc->Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	desc->Flags = unordered ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *alloc, VkDeviceMemory *memory)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_memory *m;
	D3D12_HEAP_DESC heap;
	(void)alloc;
	if (info->memoryTypeIndex >= (uint32_t)PGS12_MEMORY_TYPES - !d->upload_heap)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	m = (pgs12_memory *)calloc(1, sizeof(*m));
	if (!m)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	m->size = (info->allocationSize + PGS12_PLACEMENT - 1) & ~(UINT64)(PGS12_PLACEMENT - 1);
	memset(&heap, 0, sizeof(heap));
	heap.SizeInBytes = m->size;
	heap.Alignment = PGS12_PLACEMENT;
	heap.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
	heap.Flags = info->memoryTypeIndex == PGS12_MEMORY_TEXTURES ? D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES :
	             info->memoryTypeIndex == PGS12_MEMORY_TARGETS ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES :
	                                                             D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
	if (info->memoryTypeIndex == PGS12_MEMORY_HOST)
	{
		/* memory the CPU reads and writes, and the GPU does too */
		heap.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
		heap.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
		heap.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
	}
	else if (info->memoryTypeIndex == PGS12_MEMORY_UPLOAD)
		heap.Properties.Type = PGS12_HEAP_TYPE_GPU_UPLOAD;
	if (FAILED(ID3D12Device_CreateHeap(d->dev, &heap, &pgs12_iid_heap, (void **)&m->heap)))
	{
		free(m);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	if (info->memoryTypeIndex == PGS12_MEMORY_HOST || info->memoryTypeIndex == PGS12_MEMORY_UPLOAD)
	{
		D3D12_RESOURCE_DESC desc;
		void *at = NULL;
		pgs12_buffer_desc(&desc, m->size, 0);
		if (FAILED(ID3D12Device_CreatePlacedResource(d->dev, m->heap, 0, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
				&pgs12_iid_resource, (void **)&m->whole)) ||
			FAILED(ID3D12Resource_Map(m->whole, 0, NULL, &at)))
		{
			pgs12_FreeMemory(device, PGS12_HANDLE(VkDeviceMemory, m), NULL);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
		m->mapped = (uint8_t *)at;
	}
	*memory = PGS12_HANDLE(VkDeviceMemory, m);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_MapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
	VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
	pgs12_memory *m = PGS12_PTR(pgs12_memory, memory);
	(void)device;
	(void)size;
	(void)flags;
	if (!m->mapped)
		return VK_ERROR_MEMORY_MAP_FAILED;
	*data = m->mapped + offset;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_UnmapMemory(VkDevice device, VkDeviceMemory memory)
{
	/* (mapped for as long as it lives) */
	(void)device;
	(void)memory;
}

/* (the host's memory is coherent) */
static VKAPI_ATTR VkResult VKAPI_CALL pgs12_MappedMemoryRanges(VkDevice device, uint32_t count,
	const VkMappedMemoryRange *ranges)
{
	(void)device;
	(void)count;
	(void)ranges;
	return VK_SUCCESS;
}

/* --- buffers -------------------------------------------------------------- */

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkBuffer *buffer)
{
	pgs12_buffer *b = (pgs12_buffer *)calloc(1, sizeof(*b));
	(void)device;
	(void)alloc;
	if (!b)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	b->size = info->size;
	/* (a constant buffer view is of whole 256 bytes) */
	b->width = (info->size + 255) & ~(UINT64)255;
	b->usage = info->usage;
	*buffer = PGS12_HANDLE(VkBuffer, b);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyBuffer(VkDevice device, VkBuffer buffer,
	const VkAllocationCallbacks *alloc)
{
	pgs12_buffer *b = PGS12_PTR(pgs12_buffer, buffer);
	(void)device;
	(void)alloc;
	if (!b)
		return;
	pgs12_release(b->res);
	free(b);
}

static void pgs12_no_dedicated(void *chain)
{
	VkBaseOutStructure *next;
	for (next = (VkBaseOutStructure *)chain; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
		{
			((VkMemoryDedicatedRequirements *)next)->prefersDedicatedAllocation = VK_FALSE;
			((VkMemoryDedicatedRequirements *)next)->requiresDedicatedAllocation = VK_FALSE;
		}
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetBufferMemoryRequirements2(VkDevice device,
	const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
	const pgs12_buffer *b = PGS12_PTR(pgs12_buffer, info->buffer);
	(void)device;
	req->memoryRequirements.size = b->width;
	req->memoryRequirements.alignment = PGS12_PLACEMENT;
	req->memoryRequirements.memoryTypeBits = (1u << PGS12_MEMORY_DEVICE) | (1u << PGS12_MEMORY_HOST) |
		(PGS12_PTR(pgs12_device, device)->upload_heap ? 1u << PGS12_MEMORY_UPLOAD : 0);
	pgs12_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_BindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
	VkDeviceSize offset)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_buffer *b = PGS12_PTR(pgs12_buffer, buffer);
	pgs12_memory *m = PGS12_PTR(pgs12_memory, memory);
	D3D12_RESOURCE_DESC desc;
	/* (every buffer's: a fill is a dispatch that writes it) */
	pgs12_buffer_desc(&desc, b->width, 1);
	if (FAILED(ID3D12Device_CreatePlacedResource(d->dev, m->heap, offset, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
			&pgs12_iid_resource, (void **)&b->res)))
	{
		pgs12_refuse("a buffer could not be placed in its memory");
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	b->va = ID3D12Resource_GetGPUVirtualAddress(b->res);
	b->fresh = 1;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateBufferView(VkDevice device, const VkBufferViewCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkBufferView *view)
{
	pgs12_buffer_view *v;
	DXGI_FORMAT format;
	unsigned bytes;
	(void)device;
	(void)alloc;
	switch (info->format)
	{
	case VK_FORMAT_R8_UINT:
		format = DXGI_FORMAT_R8_UINT;
		bytes = 1;
		break;
	case VK_FORMAT_R32_SFLOAT:
		format = DXGI_FORMAT_R32_FLOAT;
		bytes = 4;
		break;
	default:
		pgs12_refuse("a buffer view of a format not known here");
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	v = (pgs12_buffer_view *)calloc(1, sizeof(*v));
	if (!v)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	v->buffer = PGS12_PTR(pgs12_buffer, info->buffer);
	v->format = format;
	v->texel_bytes = bytes;
	v->offset = info->offset;
	v->range = info->range == VK_WHOLE_SIZE ? v->buffer->size - info->offset : info->range;
	*view = PGS12_HANDLE(VkBufferView, v);
	return VK_SUCCESS;
}

/* (what is memory of the host's and nothing else) */
static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyBufferView(VkDevice device, VkBufferView view,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_buffer_view, view));
}

/* --- images --------------------------------------------------------------- */

static DXGI_FORMAT pgs12_format(VkFormat format, unsigned *bytes)
{
	switch (format)
	{
	case VK_FORMAT_R8G8B8A8_UNORM:
		*bytes = 4;
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case VK_FORMAT_R32G32_UINT:
		*bytes = 8;
		return DXGI_FORMAT_R32G32_UINT;
	case VK_FORMAT_R16G16_SFLOAT:
		*bytes = 4;
		return DXGI_FORMAT_R16G16_FLOAT;
	case VK_FORMAT_R32_SFLOAT:
		*bytes = 4;
		return DXGI_FORMAT_R32_FLOAT;
	case VK_FORMAT_R8_UNORM:
		*bytes = 1;
		return DXGI_FORMAT_R8_UNORM;
	default:
		*bytes = 0;
		return DXGI_FORMAT_UNKNOWN;
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateImage(VkDevice device, const VkImageCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkImage *image)
{
	pgs12_image *i;
	unsigned bytes;
	const DXGI_FORMAT format = pgs12_format(info->format, &bytes);
	(void)device;
	(void)alloc;
	if (!bytes || info->imageType != VK_IMAGE_TYPE_2D || info->samples != VK_SAMPLE_COUNT_1_BIT)
	{
		pgs12_refuse("an image of a kind not known here");
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	i = (pgs12_image *)calloc(1, sizeof(*i));
	if (!i)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	i->usage = info->usage;
	i->levels = info->mipLevels;
	i->layers = info->arrayLayers;
	i->desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	i->desc.Width = info->extent.width;
	i->desc.Height = info->extent.height;
	i->desc.DepthOrArraySize = (UINT16)info->arrayLayers;
	i->desc.MipLevels = (UINT16)info->mipLevels;
	i->desc.Format = format;
	i->desc.SampleDesc.Count = 1;
	/* made in the state its first use takes it in, mostly */
	i->state = D3D12_RESOURCE_STATE_COPY_DEST;
	if (info->usage & VK_IMAGE_USAGE_STORAGE_BIT)
	{
		i->desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		i->state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	}
	if (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
	{
		i->desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		i->state = D3D12_RESOURCE_STATE_RENDER_TARGET;
	}
	i->fresh = 1;
	*image = PGS12_HANDLE(VkImage, i);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyImage(VkDevice device, VkImage image,
	const VkAllocationCallbacks *alloc)
{
	pgs12_image *i = PGS12_PTR(pgs12_image, image);
	(void)device;
	(void)alloc;
	if (!i)
		return;
	pgs12_release(i->res);
	free(i);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetImageMemoryRequirements(VkDevice device, VkImage image,
	VkMemoryRequirements *req)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_image *i = PGS12_PTR(pgs12_image, image);
	const int target = (i->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;
	pgs12_allocation_info_fn allocation_info;
	D3D12_RESOURCE_ALLOCATION_INFO info;
	unsigned bytes = i->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? 4 : 8;

	memcpy(&allocation_info, &d->dev->lpVtbl->GetResourceAllocationInfo, sizeof(allocation_info));
	memset(&info, 0, sizeof(info));
	/* a small texture, as most of the PS2's are, on 4 KB rather than 64 */
	i->desc.Alignment = 0;
	if (!target && i->desc.Width * i->desc.Height * bytes <= PGS12_PLACEMENT)
	{
		i->desc.Alignment = PGS12_SMALL_PLACEMENT;
		allocation_info(d->dev, &info, 0, 1, &i->desc);
		if (info.Alignment != PGS12_SMALL_PLACEMENT || info.SizeInBytes == ~(UINT64)0)
			i->desc.Alignment = 0;
	}
	if (!i->desc.Alignment)
		allocation_info(d->dev, &info, 0, 1, &i->desc);
	req->size = info.SizeInBytes;
	req->alignment = info.Alignment;
	req->memoryTypeBits = 1u << (target ? PGS12_MEMORY_TARGETS : PGS12_MEMORY_TEXTURES);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetImageMemoryRequirements2(VkDevice device,
	const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
	pgs12_GetImageMemoryRequirements(device, info->image, &req->memoryRequirements);
	pgs12_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory,
	VkDeviceSize offset)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_image *i = PGS12_PTR(pgs12_image, image);
	pgs12_memory *m = PGS12_PTR(pgs12_memory, memory);
	D3D12_CLEAR_VALUE clear;
	memset(&clear, 0, sizeof(clear));
	clear.Format = i->desc.Format;
	if (FAILED(ID3D12Device_CreatePlacedResource(d->dev, m->heap, offset, &i->desc, i->state,
			(i->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ? &clear : NULL, &pgs12_iid_resource,
			(void **)&i->res)))
	{
		pgs12_refuse("an image could not be placed in its memory");
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkImageView *view)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_image_view *v = (pgs12_image_view *)calloc(1, sizeof(*v));
	unsigned bytes;
	(void)alloc;
	if (!v)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	v->image = PGS12_PTR(pgs12_image, info->image);
	v->format = pgs12_format(info->format, &bytes);
	v->is_array = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	v->base_level = info->subresourceRange.baseMipLevel;
	v->levels = info->subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS ? v->image->levels - v->base_level :
	                                                                          info->subresourceRange.levelCount;
	v->base_layer = info->subresourceRange.baseArrayLayer;
	v->layers = info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS ? v->image->layers - v->base_layer :
	                                                                            info->subresourceRange.layerCount;
	v->target = -1;
	if (!bytes || (info->viewType != VK_IMAGE_VIEW_TYPE_2D && !v->is_array))
	{
		pgs12_refuse("an image view of a kind not known here");
		free(v);
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	if ((v->image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && v->image->layers == 1)
	{
		D3D12_RENDER_TARGET_VIEW_DESC desc;
		if (d->num_free_targets)
			v->target = d->free_targets[--d->num_free_targets];
		else if (d->targets_used < PGS12_TARGET_VIEWS)
			v->target = (int)d->targets_used++;
		else
		{
			pgs12_refuse("more views to draw to than there are here");
			free(v);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
		memset(&desc, 0, sizeof(desc));
		desc.Format = v->format;
		desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
		desc.Texture2D.MipSlice = v->base_level;
		ID3D12Device_CreateRenderTargetView(d->dev, v->image->res, &desc, pgs12_target_at(d, v->target));
	}
	*view = PGS12_HANDLE(VkImageView, v);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyImageView(VkDevice device, VkImageView view,
	const VkAllocationCallbacks *alloc)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_image_view *v = PGS12_PTR(pgs12_image_view, view);
	(void)alloc;
	if (!v)
		return;
	if (v->target >= 0)
		d->free_targets[d->num_free_targets++] = (uint16_t)v->target;
	free(v);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateSampler(VkDevice device, const VkSamplerCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkSampler *sampler)
{
	pgs12_sampler *s = (pgs12_sampler *)calloc(1, sizeof(*s));
	const D3D12_TEXTURE_ADDRESS_MODE address = info->addressModeU == VK_SAMPLER_ADDRESS_MODE_REPEAT ?
		D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	(void)device;
	(void)alloc;
	if (!s)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	/* (the filter's bits: mip, mag, min, each linear or not) */
	s->desc.Filter = (D3D12_FILTER)((info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? 1 : 0) |
		(info->magFilter == VK_FILTER_LINEAR ? 4 : 0) | (info->minFilter == VK_FILTER_LINEAR ? 16 : 0));
	s->desc.AddressU = s->desc.AddressV = s->desc.AddressW = address;
	s->desc.MipLODBias = info->mipLodBias;
	s->desc.MaxAnisotropy = 1;
	s->desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	s->desc.MinLOD = info->minLod;
	s->desc.MaxLOD = info->maxLod;
	*sampler = PGS12_HANDLE(VkSampler, s);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroySampler(VkDevice device, VkSampler sampler,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_sampler, sampler));
}

/* The state an image is in for a Vulkan layout. */
static D3D12_RESOURCE_STATES pgs12_layout_state(const pgs12_image *image, VkImageLayout layout)
{
	switch (layout)
	{
	case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
	case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
		return D3D12_RESOURCE_STATE_RENDER_TARGET;
	case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL:
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		return PGS12_STATE_SAMPLED;
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		return D3D12_RESOURCE_STATE_COPY_SOURCE;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		return D3D12_RESOURCE_STATE_COPY_DEST;
	case VK_IMAGE_LAYOUT_GENERAL:
		return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
		return pgs12_dev->present_state;
	default:
		/* undefined: whatever it is in */
		return image->state;
	}
}

struct ID3D12Resource *pgs12_image_resource(VkImage image, unsigned *format)
{
	pgs12_image *i = PGS12_PTR(pgs12_image, image);
	*format = (unsigned)i->desc.Format;
	return (struct ID3D12Resource *)i->res;
}

void pgs12_set_present_state(unsigned state)
{
	if (pgs12_dev)
		pgs12_dev->present_state = (D3D12_RESOURCE_STATES)state;
}

/* --- keys: what names a pipeline in the pipeline cache ------------------- */

static uint64_t pgs12_key_bytes(uint64_t key, const void *data, size_t size)
{
	const uint8_t *bytes = (const uint8_t *)data;
	size_t i;
	for (i = 0; i < size; i++)
		key = (key ^ bytes[i]) * (((uint64_t)0x100u << 32) | 0x1b3u);
	return key;
}

#define PGS12_KEY_SEED (((uint64_t)0xcbf29ce4u << 32) | 0x84222325u)

/* --- shader modules -------------------------------------------------------- */

/* The texture analysis' two modules are not in the bank: numbered after it */
enum
{
	PGS12_MODULE_ANALYSIS = PGS_DXIL_MODULE_COUNT + 1,
	PGS12_MODULE_ANALYSIS_NO16
};

static unsigned pgs12_module_by_hash(uint64_t hash)
{
	const uint32_t high = (uint32_t)(hash >> 32), low = (uint32_t)hash;
	if (high == pgs_dxil_sampler_feedback_nobda_hash[0] && low == pgs_dxil_sampler_feedback_nobda_hash[1])
		return PGS12_MODULE_ANALYSIS;
	if (high == pgs_dxil_sampler_feedback_nobda_no16_hash[0] && low == pgs_dxil_sampler_feedback_nobda_no16_hash[1])
		return PGS12_MODULE_ANALYSIS_NO16;
	return pgs_dxil_bank_module_by_hash(hash);
}

/* A module is its number in the bank (and one: a handle is not null) */
static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkShaderModule *module)
{
	(void)device;
	(void)alloc;
	/* (FNV-1a 64: pgs12_key_bytes) */
	*module = PGS12_HANDLE(VkShaderModule,
		(uintptr_t)pgs12_module_by_hash(pgs12_key_bytes(PGS12_KEY_SEED, info->pCode, info->codeSize)) + 1);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyShaderModule(VkDevice device, VkShaderModule module,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)module;
	(void)alloc;
}

/* --- layouts --------------------------------------------------------------- */

/* A place among @l's buffers in the root signature, or -1: none left */
static int8_t pgs12_add_root(pgs12_set_layout *l, D3D12_ROOT_PARAMETER_TYPE type, uint32_t binding)
{
	if (l->root_count == PGS12_MAX_SET_ROOTS)
		return -1;
	l->root_types[l->root_count] = (uint8_t)type;
	l->root_registers[l->root_count] = (uint8_t)binding;
	return (int8_t)l->root_count++;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateDescriptorSetLayout(VkDevice device,
	const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *layout)
{
	pgs12_set_layout *l = (pgs12_set_layout *)calloc(1, sizeof(*l));
	uint32_t i;
	(void)device;
	(void)alloc;
	if (!l)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	for (i = 0; i < info->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding *from = &info->pBindings[i];
		pgs12_set_binding *b;
		if (from->binding >= PGS12_MAX_BINDINGS)
			goto refused;
		b = &l->bindings[from->binding];
		b->used = 1;
		b->type = (uint8_t)from->descriptorType;
		b->count = from->descriptorCount;
		b->slot = l->table_count;
		b->root = b->root_srv = -1;
		if (b->count == 1 && from->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
			b->root = pgs12_add_root(l, D3D12_ROOT_PARAMETER_TYPE_CBV, from->binding);
		else if (b->count == 1 && from->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
		{
			const int read_only = from->binding == PGS12_READ_ONLY_WORK_LIST ||
				from->binding == PGS12_READ_ONLY_HEURISTIC;
			if (l->root_count + 1 + read_only <= PGS12_MAX_SET_ROOTS)
			{
				b->root = pgs12_add_root(l, D3D12_ROOT_PARAMETER_TYPE_UAV, from->binding);
				if (read_only)
					b->root_srv = pgs12_add_root(l, D3D12_ROOT_PARAMETER_TYPE_SRV, from->binding);
			}
		}
		if (b->root >= 0)
			continue;
		if (from->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
			from->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		{
			if (l->sampler_count + b->count > PGS12_MAX_SET_SAMPLERS)
				goto refused;
			b->has_sampler = 1;
			b->sampler_slot = (uint8_t)l->sampler_count;
			l->sampler_count += b->count;
		}
		if (from->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER)
			l->table_count += b->count;
		if (from->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
			l->table_count += b->count;
	}
	*layout = PGS12_HANDLE(VkDescriptorSetLayout, l);
	return VK_SUCCESS;

refused:
	pgs12_refuse("a descriptor set layout with more than a set has here");
	free(l);
	return VK_ERROR_OUT_OF_HOST_MEMORY;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_set_layout, layout));
}

/* What a root signature of version 1.1 says of a range: its descriptors
 * stay as they are once a table with them is set, as Vulkan asks of a set,
 * so the driver may take them up then instead of at each access. (What
 * they are of may still change; accesses past a buffer's end stay
 * harmless.) The textures of an array are written while others of it are
 * in use, and of a storage buffer's SRVs most are not written at all. */
#define PGS12_RANGE_KEPT ((D3D12_DESCRIPTOR_RANGE_FLAGS)(0x10000 | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE))
#define PGS12_RANGE_VOLATILE ((D3D12_DESCRIPTOR_RANGE_FLAGS)(D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | \
	D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE))
#define PGS12_RANGE_SAMPLERS D3D12_DESCRIPTOR_RANGE_FLAG_NONE

static void pgs12_range(D3D12_DESCRIPTOR_RANGE1 *range, D3D12_DESCRIPTOR_RANGE_TYPE type,
	D3D12_DESCRIPTOR_RANGE_FLAGS flags, uint32_t count, unsigned binding, unsigned space, uint32_t slot)
{
	range->RangeType = type;
	range->NumDescriptors = count;
	range->BaseShaderRegister = binding;
	range->RegisterSpace = space;
	range->Flags = flags;
	range->OffsetInDescriptorsFromTableStart = slot;
}

/* @set's ranges, as many as are returned: its table's, or its samplers' */
static unsigned pgs12_set_ranges(const pgs12_set_layout *layout, unsigned set, int samplers,
	D3D12_DESCRIPTOR_RANGE1 *ranges)
{
	unsigned n = 0, binding;
	for (binding = 0; binding < PGS12_MAX_BINDINGS; binding++)
	{
		const pgs12_set_binding *b = &layout->bindings[binding];
		if (!b->used || b->root >= 0)
			continue;
		if (samplers)
		{
			if (b->has_sampler)
				pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, PGS12_RANGE_SAMPLERS, b->count, binding, set,
				            b->sampler_slot);
			continue;
		}
		switch (b->type)
		{
		case VK_DESCRIPTOR_TYPE_SAMPLER:
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
			pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_CBV, PGS12_RANGE_VOLATILE, b->count, binding, set, b->slot);
			break;
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_UAV, PGS12_RANGE_KEPT, b->count, binding, set, b->slot);
			pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, PGS12_RANGE_VOLATILE, b->count, binding, set,
			            b->slot + b->count);
			break;
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
			pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_UAV, PGS12_RANGE_KEPT, b->count, binding, set, b->slot);
			break;
		default:
			pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, b->count > 1 ? PGS12_RANGE_VOLATILE : PGS12_RANGE_KEPT,
			            b->count, binding, set, b->slot);
			/* The textures of an array of them are read as 2D and as 2D
			 * arrays, which the bank's modules declare in two spaces: the
			 * same descriptors in both. */
			if (b->count > 1)
				pgs12_range(&ranges[n++], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, PGS12_RANGE_VOLATILE, b->count, binding,
				            PGS12_ARRAY_ALIAS_SPACE, b->slot);
			break;
		}
	}
	return n;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyPipelineLayout(VkDevice device, VkPipelineLayout layout,
	const VkAllocationCallbacks *alloc)
{
	pgs12_pipeline_layout *l = PGS12_PTR(pgs12_pipeline_layout, layout);
	(void)device;
	(void)alloc;
	if (!l)
		return;
	pgs12_release(l->root);
	free(l);
}

/* @desc as version 1.0 has it: the same without the flags */
static HRESULT pgs12_serialize_root_1_0(const D3D12_ROOT_SIGNATURE_DESC1 *desc, ID3DBlob **blob, ID3DBlob **errors)
{
	D3D12_ROOT_PARAMETER params[PGS12_MAX_ROOT_PARAMS];
	D3D12_ROOT_SIGNATURE_DESC old;
	D3D12_DESCRIPTOR_RANGE *ranges =
		(D3D12_DESCRIPTOR_RANGE *)calloc(PGS12_MAX_SETS * PGS12_MAX_BINDINGS * 3, sizeof(*ranges));
	unsigned i, k, n = 0;
	HRESULT hr;
	if (!ranges)
		return E_OUTOFMEMORY;
	memset(params, 0, sizeof(params));
	memset(&old, 0, sizeof(old));
	for (i = 0; i < desc->NumParameters; i++)
	{
		const D3D12_ROOT_PARAMETER1 *from = &desc->pParameters[i];
		params[i].ParameterType = from->ParameterType;
		params[i].ShaderVisibility = from->ShaderVisibility;
		if (from->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
		{
			params[i].DescriptorTable.NumDescriptorRanges = from->DescriptorTable.NumDescriptorRanges;
			params[i].DescriptorTable.pDescriptorRanges = &ranges[n];
			for (k = 0; k < from->DescriptorTable.NumDescriptorRanges; k++, n++)
			{
				const D3D12_DESCRIPTOR_RANGE1 *range = &from->DescriptorTable.pDescriptorRanges[k];
				ranges[n].RangeType = range->RangeType;
				ranges[n].NumDescriptors = range->NumDescriptors;
				ranges[n].BaseShaderRegister = range->BaseShaderRegister;
				ranges[n].RegisterSpace = range->RegisterSpace;
				ranges[n].OffsetInDescriptorsFromTableStart = range->OffsetInDescriptorsFromTableStart;
			}
		}
		else if (from->ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
			params[i].Constants = from->Constants;
		else
		{
			params[i].Descriptor.ShaderRegister = from->Descriptor.ShaderRegister;
			params[i].Descriptor.RegisterSpace = from->Descriptor.RegisterSpace;
		}
	}
	old.NumParameters = desc->NumParameters;
	old.pParameters = params;
	old.Flags = desc->Flags;
	hr = D3D12SerializeRootSignature(&old, D3D_ROOT_SIGNATURE_VERSION_1, blob, errors);
	free(ranges);
	return hr;
}

/* A root signature from its description, and its key. NULL: refused. */
static ID3D12RootSignature *pgs12_root_signature(pgs12_device *d, const D3D12_ROOT_SIGNATURE_DESC1 *desc, uint64_t *key)
{
	ID3D12RootSignature *root = NULL;
	ID3DBlob *blob = NULL, *errors = NULL;
	HRESULT hr = E_FAIL;
	if (d->serialize_root)
	{
		D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned;
		memset(&versioned, 0, sizeof(versioned));
		versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
		versioned.Desc_1_1 = *desc;
		hr = d->serialize_root(&versioned, &blob, &errors);
		if (FAILED(hr))
		{
			pgs12_release(blob);
			pgs12_release(errors);
			blob = errors = NULL;
		}
	}
	if (FAILED(hr))
		hr = pgs12_serialize_root_1_0(desc, &blob, &errors);
	if (SUCCEEDED(hr))
	{
		if (key)
			*key = pgs12_key_bytes(PGS12_KEY_SEED, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
		if (FAILED(ID3D12Device_CreateRootSignature(d->dev, 0, ID3D10Blob_GetBufferPointer(blob),
				ID3D10Blob_GetBufferSize(blob), &pgs12_iid_root_signature, (void **)&root)))
			root = NULL;
	}
	pgs12_release(blob);
	pgs12_release(errors);
	return root;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkPipelineLayout *layout)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_pipeline_layout *l;
	D3D12_ROOT_PARAMETER1 params[PGS12_MAX_ROOT_PARAMS];
	D3D12_DESCRIPTOR_RANGE1 *ranges;
	D3D12_ROOT_SIGNATURE_DESC1 desc;
	unsigned num_params = 0, num_ranges = 0, words, set, samplers;
	uint32_t push_bytes = 0, i;
	(void)alloc;

	for (i = 0; i < info->pushConstantRangeCount; i++)
		if (info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size > push_bytes)
			push_bytes = info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size;
	if (info->setLayoutCount > PGS12_MAX_SETS || push_bytes > PGS12_MAX_PUSH_BYTES)
	{
		pgs12_refuse("a pipeline layout with more than one has here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	l = (pgs12_pipeline_layout *)calloc(1, sizeof(*l));
	ranges = (D3D12_DESCRIPTOR_RANGE1 *)calloc(PGS12_MAX_SETS * PGS12_MAX_BINDINGS * 3, sizeof(*ranges));
	if (!l || !ranges)
	{
		free(l);
		free(ranges);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	memset(params, 0, sizeof(params));
	memset(l->param_table, -1, sizeof(l->param_table));
	memset(l->param_samplers, -1, sizeof(l->param_samplers));
	memset(l->param_roots, -1, sizeof(l->param_roots));
	l->param_push = -1;
	l->set_count = info->setLayoutCount;
	if (push_bytes)
	{
		l->push_words = (push_bytes + 3) / 4;
		l->param_push = (int8_t)num_params;
		params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		params[num_params].Constants.RegisterSpace = PGS12_PUSH_SPACE;
		params[num_params++].Constants.Num32BitValues = l->push_words;
	}
	words = l->push_words;
	/* The buffers' addresses right in the root signature. Drivers read
	 * constants from there as from a buffer bound, NVIDIA's from its
	 * constant cache's own slots, but one behind a table as any memory;
	 * nothing writes one while a dispatch reads it. A storage buffer's
	 * access is the address and an offset, no descriptor read and no size
	 * checked, as on Vulkan, where robust access is not asked for. */
	for (set = 0; set < info->setLayoutCount; set++)
	{
		const pgs12_set_layout *from = PGS12_PTR(pgs12_set_layout, info->pSetLayouts[set]);
		if (!from || !from->root_count)
			continue;
		l->param_roots[set] = (int8_t)num_params;
		for (i = 0; i < from->root_count; i++)
		{
			D3D12_ROOT_PARAMETER1 *param = &params[num_params++];
			param->ParameterType = (D3D12_ROOT_PARAMETER_TYPE)from->root_types[i];
			param->Descriptor.ShaderRegister = from->root_registers[i];
			param->Descriptor.RegisterSpace = set;
			param->Descriptor.Flags = from->root_types[i] == D3D12_ROOT_PARAMETER_TYPE_CBV ?
				D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE : D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			words += 2;
		}
	}
	for (set = 0; set < info->setLayoutCount; set++)
	{
		const pgs12_set_layout *from = PGS12_PTR(pgs12_set_layout, info->pSetLayouts[set]);
		for (samplers = 0; from && samplers < 2; samplers++)
		{
			const unsigned n = pgs12_set_ranges(from, set, (int)samplers, &ranges[num_ranges]);
			if (!n)
				continue;
			(samplers ? l->param_samplers : l->param_table)[set] = (int8_t)num_params;
			params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[num_params].DescriptorTable.NumDescriptorRanges = n;
			params[num_params++].DescriptorTable.pDescriptorRanges = &ranges[num_ranges];
			num_ranges += n;
			words++;
		}
	}
	if (words > PGS12_MAX_ROOT_WORDS)
		pgs12_refuse("a pipeline layout past a root signature's 64 words");
	memset(&desc, 0, sizeof(desc));
	desc.NumParameters = num_params;
	desc.pParameters = params;
	l->root = pgs12_root_signature(d, &desc, &l->key);
	free(ranges);
	if (!l->root)
	{
		pgs12_refuse("a pipeline layout's root signature was not made");
		free(l);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*layout = PGS12_HANDLE(VkPipelineLayout, l);
	return VK_SUCCESS;
}

/* --- the pipeline cache ----------------------------------------------------- */

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyPipelineCache(VkDevice device, VkPipelineCache cache,
	const VkAllocationCallbacks *alloc)
{
	pgs12_pipeline_cache *c = PGS12_PTR(pgs12_pipeline_cache, cache);
	(void)device;
	(void)alloc;
	if (!c)
		return;
	pgs12_release(c->library);
	free(c);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkPipelineCache *cache)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_pipeline_cache *c = (pgs12_pipeline_cache *)calloc(1, sizeof(*c));
	ID3D12Device1 *dev1 = NULL;
	unsigned i;
	(void)alloc;
	if (!c)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	retro_atomic_int_init(&c->stored, 0);
	for (i = 0; i < PGS12_NAME_LOCKS; i++)
		retro_atomic_int_init(&c->locks[i], 0);
	if (SUCCEEDED(ID3D12Device_QueryInterface(d->dev, &pgs12_iid_device1, (void **)&dev1)))
	{
		/* (one another driver or another adapter wrote is refused: the
		 * pipelines are made again) */
		if (info->initialDataSize && SUCCEEDED(ID3D12Device1_CreatePipelineLibrary(dev1, info->pInitialData,
				info->initialDataSize, &pgs12_iid_pipeline_library, (void **)&c->library)))
		{
			c->given = (const uint8_t *)info->pInitialData;
			c->given_size = info->initialDataSize;
		}
		else if (FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, NULL, 0, &pgs12_iid_pipeline_library,
				(void **)&c->library)))
			c->library = NULL;
		ID3D12Device1_Release(dev1);
	}
	*cache = PGS12_HANDLE(VkPipelineCache, c);
	return VK_SUCCESS;
}

/* For when no thread makes pipelines any more. What it was given, byte for
 * byte, when the session added nothing. */
static VKAPI_ATTR VkResult VKAPI_CALL pgs12_GetPipelineCacheData(VkDevice device, VkPipelineCache cache, size_t *size,
	void *data)
{
	pgs12_pipeline_cache *c = PGS12_PTR(pgs12_pipeline_cache, cache);
	size_t bytes;
	(void)device;
	if (!retro_atomic_load_acquire_int(&c->stored) || !c->library)
		bytes = c->given_size;
	else
		bytes = ((pgs12_library_size_fn)PGS12_METHOD(c->library, PGS12_SLOT_LIBRARY_SIZE))(c->library);
	if (data)
	{
		if (*size < bytes)
			return VK_INCOMPLETE;
		if (!retro_atomic_load_acquire_int(&c->stored) || !c->library)
			memcpy(data, c->given, bytes);
		else if (FAILED(((pgs12_library_serialize_fn)PGS12_METHOD(c->library, PGS12_SLOT_LIBRARY_SERIALIZE))(
				c->library, data, bytes)))
			return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*size = bytes;
	return VK_SUCCESS;
}

static void pgs12_pipeline_name(uint64_t key, WCHAR text[17])
{
	unsigned i;
	for (i = 0; i < 16; i++)
		text[i] = (WCHAR)"0123456789abcdef"[(unsigned)(key >> (60 - 4 * i)) & 15u];
	text[16] = 0;
}

/* The pipeline @desc describes, out of the cache or made, and then in the
 * cache; NULL: the device refused it. Any thread. */
static ID3D12PipelineState *pgs12_pipeline_state(pgs12_device *d, pgs12_pipeline_cache *c, uint64_t key, int compute,
	const void *desc)
{
	ID3D12PipelineState *state = NULL;
	WCHAR name[17];
	HRESULT hr;
	IUnknown *library = c ? c->library : NULL;

	pgs12_pipeline_name(key, name);
	if (library && c->given_size)
	{
		retro_atomic_int_t *lock = &c->locks[(unsigned)key % PGS12_NAME_LOCKS];
		if (!(retro_atomic_fetch_or_int(lock, 1) & 1))
		{
			hr = ((pgs12_library_load_fn)PGS12_METHOD(library, compute ? PGS12_SLOT_LIBRARY_LOAD_COMPUTE :
				PGS12_SLOT_LIBRARY_LOAD_GRAPHICS))(library, name, desc, &pgs12_iid_pipeline_state, (void **)&state);
			retro_atomic_fetch_and_int(lock, ~1);
			if (SUCCEEDED(hr) && state)
			{
				retro_atomic_fetch_add_int(&d->counts[2], 1);
				return state;
			}
		}
	}
	hr = compute ? ID3D12Device_CreateComputePipelineState(d->dev, (const D3D12_COMPUTE_PIPELINE_STATE_DESC *)desc,
			&pgs12_iid_pipeline_state, (void **)&state) :
		ID3D12Device_CreateGraphicsPipelineState(d->dev, (const D3D12_GRAPHICS_PIPELINE_STATE_DESC *)desc,
			&pgs12_iid_pipeline_state, (void **)&state);
	if (FAILED(hr))
		return NULL;
	retro_atomic_fetch_add_int(&d->counts[1], 1);
	/* (refused for a name it has: one two threads made at once) */
	if (library && SUCCEEDED(((pgs12_library_store_fn)PGS12_METHOD(library, PGS12_SLOT_LIBRARY_STORE))(library, name,
			state)))
		retro_atomic_fetch_add_int(&c->stored, 1);
	return state;
}

/* --- pipelines -------------------------------------------------------------- */

static int pgs12_compare_entry(const void *a, const void *b)
{
	const pgs_dxil_entry *x = (const pgs_dxil_entry *)a;
	const pgs_dxil_entry *y = (const pgs_dxil_entry *)b;
	unsigned c;
	if (x->module != y->module)
		return x->module < y->module ? -1 : 1;
	if (x->wave != y->wave)
		return x->wave < y->wave ? -1 : 1;
	if (x->spec_mask != y->spec_mask)
		return x->spec_mask < y->spec_mask ? -1 : 1;
	for (c = 0; c < 8; c++)
		if (x->spec[c] != y->spec[c])
			return x->spec[c] < y->spec[c] ? -1 : 1;
	return 0;
}

static unsigned pgs12_stage_module(const VkPipelineShaderStageCreateInfo *stage)
{
	return (unsigned)((uintptr_t)stage->module - 1);
}

/* The DXIL of @stage, of the bank's @module, and the key it goes by; 0 when
 * the bank has not got it */
static int pgs12_stage_code(const pgs12_device *d, const VkPipelineShaderStageCreateInfo *stage, unsigned module,
	D3D12_SHADER_BYTECODE *code, uint64_t *key)
{
	const VkSpecializationInfo *spec = stage->pSpecializationInfo;
	const VkBaseInStructure *chain;
	const pgs_dxil_entry *e;
	pgs_dxil_entry want;
	uint32_t wave = 0, i;

	memset(&want, 0, sizeof(want));
	if (module == PGS12_MODULE_ANALYSIS || module == PGS12_MODULE_ANALYSIS_NO16)
	{
		const int no16 = module == PGS12_MODULE_ANALYSIS_NO16;
		code->pShaderBytecode = no16 ? pgs_dxil_sampler_feedback_nobda_no16 : pgs_dxil_sampler_feedback_nobda;
		code->BytecodeLength = no16 ? PGS_DXIL_SAMPLER_FEEDBACK_NOBDA_NO16_SIZE : PGS_DXIL_SAMPLER_FEEDBACK_NOBDA_SIZE;
		*key = pgs12_key_bytes(*key, (const uint8_t *)code->pShaderBytecode + 4, 16);
		return 1;
	}
	if (module >= PGS_DXIL_MODULE_COUNT)
		return 0;
	want.module = (uint8_t)module;
	want.wave = (uint8_t)d->wave_class;
	for (chain = (const VkBaseInStructure *)stage->pNext; chain; chain = chain->pNext)
		if (chain->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO)
			wave = ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)chain)->requiredSubgroupSize;
	if (d->wave_class == PGS_DXIL_WAVE_ANY && wave)
		want.wave = (uint8_t)(wave == 64 ? PGS_DXIL_WAVE_SIZE_64 : PGS_DXIL_WAVE_SIZE_32);
	for (i = 0; spec && i < spec->mapEntryCount; i++)
	{
		const VkSpecializationMapEntry *entry = &spec->pMapEntries[i];
		if (entry->constantID > 7 || entry->size != 4)
			return 0;
		want.spec_mask |= (uint8_t)(1u << entry->constantID);
		memcpy(&want.spec[entry->constantID], (const uint8_t *)spec->pData + entry->offset, 4);
	}
	e = (const pgs_dxil_entry *)bsearch(&want, pgs_dxil_bank_entries(), PGS_DXIL_BANK_ENTRIES, sizeof(want),
		pgs12_compare_entry);
	if (!e && want.wave != PGS_DXIL_WAVE_ANY)
	{
		/* (one that does not care for its waves) */
		want.wave = PGS_DXIL_WAVE_ANY;
		e = (const pgs_dxil_entry *)bsearch(&want, pgs_dxil_bank_entries(), PGS_DXIL_BANK_ENTRIES, sizeof(want),
			pgs12_compare_entry);
	}
	if (!e)
		return 0;
	code->pShaderBytecode = d->bank + e->offset;
	code->BytecodeLength = e->size;
	/* (the validator's digest of the module, after the container's magic) */
	*key = pgs12_key_bytes(*key, d->bank + e->offset + 4, 16);
	return 1;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyPipeline(VkDevice device, VkPipeline pipeline,
	const VkAllocationCallbacks *alloc)
{
	pgs12_pipeline *p = PGS12_PTR(pgs12_pipeline, pipeline);
	(void)device;
	(void)alloc;
	if (!p)
		return;
	pgs12_release(p->state);
	free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateComputePipelines(VkDevice device, VkPipelineCache cache,
	uint32_t count, const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc,
	VkPipeline *pipelines)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	const pgs12_pipeline_layout *layout = PGS12_PTR(pgs12_pipeline_layout, infos->layout);
	D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
	pgs12_pipeline *p;
	uint64_t key = layout->key;
	const unsigned module = pgs12_stage_module(&infos->stage);
	unsigned set, binding;
	(void)alloc;

	*pipelines = VK_NULL_HANDLE;
	if (count != 1)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	memset(&desc, 0, sizeof(desc));
	desc.pRootSignature = layout->root;
	if (!pgs12_stage_code(d, &infos->stage, module, &desc.CS, &key))
	{
		retro_atomic_fetch_add_int(&d->counts[3], 1);
		return VK_PIPELINE_COMPILE_REQUIRED;
	}
	p = (pgs12_pipeline *)calloc(1, sizeof(*p));
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	p->layout = layout;
	p->read_only_set = p->read_only_binding = -1;
	if (pgs_dxil_read_only(pgs_dxil_bank_module_name(module), &set, &binding))
	{
		p->read_only_set = (int8_t)set;
		p->read_only_binding = (int8_t)binding;
	}
	p->state = pgs12_pipeline_state(d, PGS12_PTR(pgs12_pipeline_cache, cache), key, 1, &desc);
	if (!p->state)
	{
		pgs12_refuse("the device refused a compute pipeline");
		free(p);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*pipelines = PGS12_HANDLE(VkPipeline, p);
	return VK_SUCCESS;
}

static D3D12_BLEND pgs12_blend(VkBlendFactor factor)
{
	static const uint8_t map[15] = { D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC_COLOR,
		D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_SRC_ALPHA,
		D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_BLEND_FACTOR,
		D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
		D3D12_BLEND_SRC_ALPHA_SAT };
	return (unsigned)factor < 15 ? (D3D12_BLEND)map[factor] : D3D12_BLEND_ONE;
}

/* paraLLEl-GS's graphics pipelines: a strip whose vertices the shader
 * makes, into one colour attachment (pipeline_build.c) */
static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache,
	uint32_t count, const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc,
	VkPipeline *pipelines)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	const pgs12_pipeline_layout *layout = PGS12_PTR(pgs12_pipeline_layout, infos->layout);
	const pgs12_render_pass *pass = PGS12_PTR(pgs12_render_pass, infos->renderPass);
	const VkPipelineColorBlendAttachmentState *from = infos->pColorBlendState->pAttachments;
	D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
	D3D12_RENDER_TARGET_BLEND_DESC *to = &desc.BlendState.RenderTarget[0];
	pgs12_pipeline *p;
	uint64_t key;
	unsigned modules[2];
	uint32_t i;
	(void)alloc;

	*pipelines = VK_NULL_HANDLE;
	if (count != 1 || infos->stageCount != 2 || infos->pColorBlendState->attachmentCount != 1 ||
		infos->pStages[0].stage != VK_SHADER_STAGE_VERTEX_BIT ||
		infos->pInputAssemblyState->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
		from->colorBlendOp > VK_BLEND_OP_MAX || from->alphaBlendOp > VK_BLEND_OP_MAX)
	{
		pgs12_refuse("a graphics pipeline of a kind not known here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	memset(&desc, 0, sizeof(desc));
	desc.SampleMask = 0xffffffffu;
	desc.SampleDesc.Count = 1;
	desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	desc.RasterizerState.DepthClipEnable = TRUE;
	desc.NumRenderTargets = 1;
	desc.RTVFormats[0] = pass->format;
	to->RenderTargetWriteMask = (UINT8)(from->colorWriteMask & 15u);
	to->SrcBlend = to->SrcBlendAlpha = D3D12_BLEND_ONE;
	to->DestBlend = to->DestBlendAlpha = D3D12_BLEND_ZERO;
	to->BlendOp = to->BlendOpAlpha = D3D12_BLEND_OP_ADD;
	to->LogicOp = D3D12_LOGIC_OP_NOOP;
	if (from->blendEnable)
	{
		to->BlendEnable = TRUE;
		to->SrcBlend = pgs12_blend(from->srcColorBlendFactor);
		to->DestBlend = pgs12_blend(from->dstColorBlendFactor);
		to->SrcBlendAlpha = pgs12_blend(from->srcAlphaBlendFactor);
		to->DestBlendAlpha = pgs12_blend(from->dstAlphaBlendFactor);
		/* (add, subtract, reverse subtract, min, max: one more in D3D12) */
		to->BlendOp = (D3D12_BLEND_OP)(from->colorBlendOp + 1);
		to->BlendOpAlpha = (D3D12_BLEND_OP)(from->alphaBlendOp + 1);
	}
	/* its name: the state while nothing in it points anywhere, the shaders
	 * and the root signature */
	key = pgs12_key_bytes(layout->key, &desc, sizeof(desc));
	desc.pRootSignature = layout->root;
	modules[0] = pgs12_stage_module(&infos->pStages[0]);
	modules[1] = pgs12_stage_module(&infos->pStages[1]);
	/* the quad with the outputs the pixel shader reads: D3D12 pairs them by
	 * register (pgs_dxil_conv.c) */
	if (modules[0] == PGS_DXIL_QUAD && modules[1] != PGS_DXIL_BLIT_CIRCUIT)
		modules[0] = PGS_DXIL_QUAD_POSITION;
	for (i = 0; i < 2; i++)
		if (!pgs12_stage_code(d, &infos->pStages[i], modules[i], i ? &desc.PS : &desc.VS, &key))
		{
			retro_atomic_fetch_add_int(&d->counts[3], 1);
			return VK_PIPELINE_COMPILE_REQUIRED;
		}
	p = (pgs12_pipeline *)calloc(1, sizeof(*p));
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	p->layout = layout;
	p->read_only_set = p->read_only_binding = -1;
	memcpy(p->blend_constants, infos->pColorBlendState->blendConstants, sizeof(p->blend_constants));
	p->state = pgs12_pipeline_state(d, PGS12_PTR(pgs12_pipeline_cache, cache), key, 0, &desc);
	if (!p->state)
	{
		pgs12_refuse("the device refused a graphics pipeline");
		free(p);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*pipelines = PGS12_HANDLE(VkPipeline, p);
	return VK_SUCCESS;
}

/* --- descriptor pools, sets, update templates -------------------------------- */

static int pgs12_heap_take(pgs12_device *d, uint32_t count, uint32_t *base)
{
	unsigned i;
	for (i = 0; i < d->num_free_runs; i++)
		if (d->free_runs[i].count >= count)
		{
			*base = d->free_runs[i].base;
			d->free_runs[i].base += count;
			d->free_runs[i].count -= count;
			if (!d->free_runs[i].count)
				d->free_runs[i] = d->free_runs[--d->num_free_runs];
			return 1;
		}
	if (d->heap_used + count > PGS12_HEAP_DESCRIPTORS)
		return 0;
	*base = d->heap_used;
	d->heap_used += count;
	return 1;
}

static void pgs12_heap_give(pgs12_device *d, uint32_t base, uint32_t count)
{
	if (!count)
		return;
	if (base + count == d->heap_used)
		d->heap_used = base;
	else if (d->num_free_runs < PGS12_MAX_FREE_RUNS)
	{
		d->free_runs[d->num_free_runs].base = base;
		d->free_runs[d->num_free_runs++].count = count;
	}
	/* (else lost until the device closes: pools mostly go when it does) */
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkDescriptorPool *pool)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_pool *p = (pgs12_pool *)calloc(1, sizeof(*p));
	uint32_t i;
	(void)alloc;
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	p->max_sets = info->maxSets;
	for (i = 0; i < info->poolSizeCount; i++)
		if (info->pPoolSizes[i].type != VK_DESCRIPTOR_TYPE_SAMPLER)
			p->capacity += info->pPoolSizes[i].descriptorCount *
				(info->pPoolSizes[i].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? 2 : 1);
	p->sets = (pgs12_set *)calloc(p->max_sets ? p->max_sets : 1, sizeof(*p->sets));
	if (!p->sets || !pgs12_heap_take(d, p->capacity, &p->base))
	{
		pgs12_refuse("no room for a descriptor pool");
		free(p->sets);
		free(p);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	*pool = PGS12_HANDLE(VkDescriptorPool, p);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyDescriptorPool(VkDevice device, VkDescriptorPool pool,
	const VkAllocationCallbacks *alloc)
{
	pgs12_pool *p = PGS12_PTR(pgs12_pool, pool);
	(void)alloc;
	if (!p)
		return;
	pgs12_heap_give(PGS12_PTR(pgs12_device, device), p->base, p->capacity);
	free(p->sets);
	free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_ResetDescriptorPool(VkDevice device, VkDescriptorPool pool,
	VkDescriptorPoolResetFlags flags)
{
	pgs12_pool *p = PGS12_PTR(pgs12_pool, pool);
	(void)device;
	(void)flags;
	p->used = 0;
	p->num_sets = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_AllocateDescriptorSets(VkDevice device,
	const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets)
{
	pgs12_pool *p = PGS12_PTR(pgs12_pool, info->descriptorPool);
	uint32_t i;
	(void)device;
	for (i = 0; i < info->descriptorSetCount; i++)
	{
		const pgs12_set_layout *layout = PGS12_PTR(pgs12_set_layout, info->pSetLayouts[i]);
		pgs12_set *s;
		if (p->num_sets >= p->max_sets || p->used + layout->table_count > p->capacity)
			return VK_ERROR_OUT_OF_POOL_MEMORY;
		s = &p->sets[p->num_sets++];
		memset(s, 0, sizeof(*s));
		s->layout = layout;
		s->sampler_run = -1;
		s->base = p->base + p->used;
		p->used += layout->table_count;
		sets[i] = PGS12_HANDLE(VkDescriptorSet, s);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateDescriptorUpdateTemplate(VkDevice device,
	const VkDescriptorUpdateTemplateCreateInfo *info, const VkAllocationCallbacks *alloc,
	VkDescriptorUpdateTemplate *update_template)
{
	pgs12_template *t = (pgs12_template *)malloc(sizeof(*t) +
		info->descriptorUpdateEntryCount * sizeof(t->entries[0]));
	(void)device;
	(void)alloc;
	if (!t)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	t->count = info->descriptorUpdateEntryCount;
	memcpy(t->entries, info->pDescriptorUpdateEntries, t->count * sizeof(t->entries[0]));
	*update_template = PGS12_HANDLE(VkDescriptorUpdateTemplate, t);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyDescriptorUpdateTemplate(VkDevice device,
	VkDescriptorUpdateTemplate update_template, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_template, update_template));
}

static void pgs12_set_needs(pgs12_set *set, pgs12_buffer *buffer, D3D12_RESOURCE_STATES state, uint32_t binding)
{
	pgs12_set_need *need = &set->needs[set->num_needs++];
	need->buffer = buffer;
	need->state = state;
	need->binding = binding;
}

/* One buffer descriptor of @set, written into the heap. */
static void pgs12_write_buffer(pgs12_device *d, pgs12_set *set, uint32_t binding, const VkDescriptorBufferInfo *info)
{
	const pgs12_set_binding *b = &set->layout->bindings[binding];
	const D3D12_CPU_DESCRIPTOR_HANDLE at = pgs12_cpu_at(d, set->base + b->slot);
	pgs12_buffer *buffer = PGS12_PTR(pgs12_buffer, info->buffer);
	UINT64 range;
	if (b->root >= 0)
	{
		set->roots[b->root] = buffer ? buffer->va + info->offset : 0;
		if (b->root_srv >= 0)
			set->roots[b->root_srv] = set->roots[b->root];
		if (buffer)
			pgs12_set_needs(set, buffer, b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ?
				D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER : D3D12_RESOURCE_STATE_UNORDERED_ACCESS, binding);
		return;
	}
	if (!buffer)
	{
		/* Nothing bound there: a null view, as resource binding tier 2 wants
		 * every UAV and CBV of a table to be one. */
		if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
			ID3D12Device_CreateConstantBufferView(d->dev, NULL, at);
		else
		{
			D3D12_UNORDERED_ACCESS_VIEW_DESC none;
			memset(&none, 0, sizeof(none));
			none.Format = DXGI_FORMAT_R32_TYPELESS;
			none.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
			none.Buffer.NumElements = 1;
			none.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
			ID3D12Device_CreateUnorderedAccessView(d->dev, NULL, NULL, &none, at);
		}
		return;
	}
	if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
	{
		/* All of the buffer from there, to a constant buffer's most: the
		 * shader's block may be declared longer than what was written. */
		D3D12_CONSTANT_BUFFER_VIEW_DESC view;
		UINT64 size = buffer->width - info->offset;
		if (size > D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
			size = D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16;
		view.BufferLocation = buffer->va + info->offset;
		view.SizeInBytes = (UINT)(size & ~(UINT64)255);
		ID3D12Device_CreateConstantBufferView(d->dev, &view, at);
		pgs12_set_needs(set, buffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, binding);
		return;
	}
	/* a storage buffer: its bytes, by offset */
	range = info->range == VK_WHOLE_SIZE ? buffer->size - info->offset : info->range;
	{
		D3D12_UNORDERED_ACCESS_VIEW_DESC view;
		memset(&view, 0, sizeof(view));
		view.Format = DXGI_FORMAT_R32_TYPELESS;
		view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		view.Buffer.FirstElement = info->offset / 4;
		view.Buffer.NumElements = (UINT)((range + 3) / 4);
		view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
		ID3D12Device_CreateUnorderedAccessView(d->dev, buffer->res, NULL, &view, at);
	}
	if ((buffer->usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) &&
		(binding == PGS12_READ_ONLY_WORK_LIST || binding == PGS12_READ_ONLY_HEURISTIC))
	{
		/* (one a shader may read as indirect arguments lie in it) */
		D3D12_SHADER_RESOURCE_VIEW_DESC view;
		memset(&view, 0, sizeof(view));
		view.Format = DXGI_FORMAT_R32_TYPELESS;
		view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		view.Buffer.FirstElement = info->offset / 4;
		view.Buffer.NumElements = (UINT)((range + 3) / 4);
		view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
		ID3D12Device_CreateShaderResourceView(d->dev, buffer->res, &view,
			pgs12_cpu_at(d, set->base + b->slot + b->count));
	}
	pgs12_set_needs(set, buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, binding);
}

/* A null view, where nothing is bound: a table's descriptors are all to
 * be valid once it is set. */
static void pgs12_write_nothing(pgs12_device *d, D3D12_SRV_DIMENSION dimension, D3D12_CPU_DESCRIPTOR_HANDLE at)
{
	D3D12_SHADER_RESOURCE_VIEW_DESC none;
	memset(&none, 0, sizeof(none));
	none.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	none.ViewDimension = dimension;
	none.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	if (dimension == D3D12_SRV_DIMENSION_TEXTURE2D)
		none.Texture2D.MipLevels = 1;
	else
		none.Buffer.NumElements = 1;
	ID3D12Device_CreateShaderResourceView(d->dev, NULL, &none, at);
}

static void pgs12_write_view(pgs12_device *d, pgs12_set *set, uint32_t binding, VkBufferView handle)
{
	const pgs12_buffer_view *v = PGS12_PTR(pgs12_buffer_view, handle);
	D3D12_SHADER_RESOURCE_VIEW_DESC view;
	if (!v)
	{
		pgs12_write_nothing(d, D3D12_SRV_DIMENSION_BUFFER,
			pgs12_cpu_at(d, set->base + set->layout->bindings[binding].slot));
		return;
	}
	memset(&view, 0, sizeof(view));
	view.Format = v->format;
	view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	view.Buffer.FirstElement = v->offset / v->texel_bytes;
	view.Buffer.NumElements = (UINT)(v->range / v->texel_bytes);
	ID3D12Device_CreateShaderResourceView(d->dev, v->buffer->res, &view,
		pgs12_cpu_at(d, set->base + set->layout->bindings[binding].slot));
	pgs12_set_needs(set, v->buffer, PGS12_STATE_SAMPLED, binding);
}

/* An image descriptor of @set: what a shader reads, or a compute shader
 * writes, through @info's view; and its sampler, kept for the set's run of
 * the sampler heap. */
static void pgs12_write_image(pgs12_device *d, pgs12_set *set, uint32_t binding, uint32_t element,
	const VkDescriptorImageInfo *info)
{
	const pgs12_set_binding *b = &set->layout->bindings[binding];
	const pgs12_image_view *v = PGS12_PTR(pgs12_image_view, info->imageView);
	const D3D12_CPU_DESCRIPTOR_HANDLE at = pgs12_cpu_at(d, set->base + b->slot + element);
	if (b->has_sampler)
		set->samplers[b->sampler_slot + element] = PGS12_PTR(pgs12_sampler, info->sampler);
	if (b->type == VK_DESCRIPTOR_TYPE_SAMPLER)
		return;
	if (!v && b->type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
	{
		pgs12_write_nothing(d, D3D12_SRV_DIMENSION_TEXTURE2D, at);
		return;
	}
	if (!v)
	{
		D3D12_UNORDERED_ACCESS_VIEW_DESC none;
		memset(&none, 0, sizeof(none));
		none.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		none.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		ID3D12Device_CreateUnorderedAccessView(d->dev, NULL, NULL, &none, at);
		return;
	}
	if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
	{
		D3D12_UNORDERED_ACCESS_VIEW_DESC view;
		memset(&view, 0, sizeof(view));
		view.Format = v->format;
		if (v->is_array)
		{
			view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
			view.Texture2DArray.MipSlice = v->base_level;
			view.Texture2DArray.FirstArraySlice = v->base_layer;
			view.Texture2DArray.ArraySize = v->layers;
		}
		else
		{
			view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			view.Texture2D.MipSlice = v->base_level;
		}
		ID3D12Device_CreateUnorderedAccessView(d->dev, v->image->res, NULL, &view, at);
	}
	else
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC view;
		memset(&view, 0, sizeof(view));
		view.Format = v->format;
		view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		if (v->is_array)
		{
			view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
			view.Texture2DArray.MostDetailedMip = v->base_level;
			view.Texture2DArray.MipLevels = v->levels;
			view.Texture2DArray.FirstArraySlice = v->base_layer;
			view.Texture2DArray.ArraySize = v->layers;
		}
		else
		{
			view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			view.Texture2D.MostDetailedMip = v->base_level;
			view.Texture2D.MipLevels = v->levels;
		}
		ID3D12Device_CreateShaderResourceView(d->dev, v->image->res, &view, at);
	}
}

/* The run of the sampler heap that holds @set's samplers, in its order:
 * one a different set of them, made the first time it is met. */
static void pgs12_set_samplers(pgs12_device *d, pgs12_set *set)
{
	const uint32_t count = set->layout->sampler_count;
	unsigned i, k;
	for (i = 0; i < d->num_sampler_runs; i++)
		if (d->sampler_runs[i].count == count &&
			!memcmp(d->sampler_runs[i].samplers, set->samplers, count * sizeof(set->samplers[0])))
		{
			set->sampler_run = (int)d->sampler_runs[i].base;
			return;
		}
	if (d->num_sampler_runs == PGS12_SAMPLER_RUNS || d->samplers_used + count > PGS12_SAMPLER_DESCRIPTORS)
	{
		pgs12_refuse("more different sets of samplers than there is room for");
		return;
	}
	memcpy(d->sampler_runs[i].samplers, set->samplers, count * sizeof(set->samplers[0]));
	d->sampler_runs[i].base = (uint16_t)d->samplers_used;
	d->sampler_runs[i].count = (uint16_t)count;
	d->num_sampler_runs++;
	for (k = 0; k < count; k++)
		if (set->samplers[k])
		{
			D3D12_CPU_DESCRIPTOR_HANDLE at;
			at.ptr = d->sampler_cpu + (SIZE_T)(d->samplers_used + k) * d->sampler_step;
			ID3D12Device_CreateSampler(d->dev, &set->samplers[k]->desc, at);
		}
	set->sampler_run = (int)d->samplers_used;
	d->samplers_used += count;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_UpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet descriptor_set,
	VkDescriptorUpdateTemplate update_template, const void *data)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_set *set = PGS12_PTR(pgs12_set, descriptor_set);
	const pgs12_template *t = PGS12_PTR(pgs12_template, update_template);
	unsigned i;
	/* (a template writes all of a set) */
	set->num_needs = 0;
	for (i = 0; i < t->count; i++)
	{
		const VkDescriptorUpdateTemplateEntry *e = &t->entries[i];
		const void *at = (const uint8_t *)data + e->offset;
		switch (e->descriptorType)
		{
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
			pgs12_write_buffer(d, set, e->dstBinding, (const VkDescriptorBufferInfo *)at);
			break;
		case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
			pgs12_write_view(d, set, e->dstBinding, *(const VkBufferView *)at);
			break;
		case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
		case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
		case VK_DESCRIPTOR_TYPE_SAMPLER:
			pgs12_write_image(d, set, e->dstBinding, e->dstArrayElement, (const VkDescriptorImageInfo *)at);
			break;
		default:
			pgs12_refuse("a descriptor of a kind not known here");
			break;
		}
	}
	if (set->layout->sampler_count)
		pgs12_set_samplers(d, set);
}

/* (the bindless textures, a run of them at a time) */
static VKAPI_ATTR void VKAPI_CALL pgs12_UpdateDescriptorSets(VkDevice device, uint32_t count,
	const VkWriteDescriptorSet *writes, uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	uint32_t i, k;
	(void)copy_count;
	(void)copies;
	for (i = 0; i < count; i++)
	{
		if (writes[i].descriptorType != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
		{
			pgs12_refuse("a descriptor write of a kind not known here");
			continue;
		}
		for (k = 0; k < writes[i].descriptorCount; k++)
			pgs12_write_image(d, PGS12_PTR(pgs12_set, writes[i].dstSet), writes[i].dstBinding,
				writes[i].dstArrayElement + k, &writes[i].pImageInfo[k]);
	}
}

/* --- command buffers -------------------------------------------------------- */

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkCommandPool *pool)
{
	pgs12_command_pool *p = (pgs12_command_pool *)calloc(1, sizeof(*p));
	(void)device;
	(void)info;
	(void)alloc;
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*pool = PGS12_HANDLE(VkCommandPool, p);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyCommandPool(VkDevice device, VkCommandPool pool,
	const VkAllocationCallbacks *alloc)
{
	pgs12_command_pool *p = PGS12_PTR(pgs12_command_pool, pool);
	pgs12_command_buffer *cb, *next;
	(void)device;
	(void)alloc;
	if (!p)
		return;
	for (cb = p->buffers; cb; cb = next)
	{
		next = cb->next;
		pgs12_release(cb->list);
		pgs12_release(cb->allocator);
		free(cb);
	}
	free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_ResetCommandPool(VkDevice device, VkCommandPool pool,
	VkCommandPoolResetFlags flags)
{
	/* (each list's allocator is reset where the list begins again) */
	(void)device;
	(void)pool;
	(void)flags;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_TrimCommandPool(VkDevice device, VkCommandPool pool,
	VkCommandPoolTrimFlags flags)
{
	(void)device;
	(void)pool;
	(void)flags;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_AllocateCommandBuffers(VkDevice device,
	const VkCommandBufferAllocateInfo *info, VkCommandBuffer *buffers)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_command_pool *p = PGS12_PTR(pgs12_command_pool, info->commandPool);
	uint32_t i;
	for (i = 0; i < info->commandBufferCount; i++)
	{
		pgs12_command_buffer *cb;
		for (cb = p->buffers; cb && !cb->idle; cb = cb->next)
			;
		if (!cb)
		{
			cb = (pgs12_command_buffer *)calloc(1, sizeof(*cb));
			if (!cb)
				return VK_ERROR_OUT_OF_HOST_MEMORY;
			if (FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
					&pgs12_iid_allocator, (void **)&cb->allocator)) ||
				FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, cb->allocator, NULL,
					&pgs12_iid_list, (void **)&cb->list)))
			{
				pgs12_release(cb->allocator);
				free(cb);
				return VK_ERROR_OUT_OF_DEVICE_MEMORY;
			}
			ID3D12GraphicsCommandList_Close(cb->list);
			cb->next = p->buffers;
			p->buffers = cb;
		}
		cb->idle = 0;
		buffers[i] = PGS12_HANDLE(VkCommandBuffer, cb);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
	const VkCommandBuffer *buffers)
{
	uint32_t i;
	(void)device;
	(void)pool;
	for (i = 0; i < count; i++)
		if (buffers[i])
			PGS12_PTR(pgs12_command_buffer, buffers[i])->idle = 1;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_BeginCommandBuffer(VkCommandBuffer buffer,
	const VkCommandBufferBeginInfo *info)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	ID3D12DescriptorHeap *heaps[2];
	(void)info;
	/* (the frame contexts say when: the GPU is done with it, as Vulkan
	 * asks of a command buffer that begins again) */
	if (FAILED(ID3D12CommandAllocator_Reset(cb->allocator)) ||
		FAILED(ID3D12GraphicsCommandList_Reset(cb->list, cb->allocator, NULL)))
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	heaps[0] = pgs12_dev->heap;
	heaps[1] = pgs12_dev->sampler_heap;
	ID3D12GraphicsCommandList_SetDescriptorHeaps(cb->list, 2, heaps);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(cb->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	memset(cb->bound, 0, sizeof(cb->bound));
	cb->num_barriers = 0;
	cb->uav_barrier = 0;
	cb->ops_buffer = NULL;
	cb->serial = 1;
	cb->command = 0;
	cb->num_tracked = 0;
	/* every buffer is in the common state again */
	if (!++cb->generation)
	{
		memset(cb->tracked, 0, sizeof(cb->tracked));
		cb->generation = 1;
	}
	return VK_SUCCESS;
}

/* The barriers gathered, recorded in one call. */
static void pgs12_flush_barriers(pgs12_command_buffer *cb)
{
	if (cb->uav_barrier)
	{
		D3D12_RESOURCE_BARRIER *b = &cb->barriers[cb->num_barriers++];
		memset(b, 0, sizeof(*b));
		b->Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		cb->uav_barrier = 0;
	}
	if (cb->num_barriers)
		ID3D12GraphicsCommandList_ResourceBarrier(cb->list, cb->num_barriers, cb->barriers);
	cb->num_barriers = 0;
}

/* (always one free after, for the UAVs' own) */
static D3D12_RESOURCE_BARRIER *pgs12_barrier(pgs12_command_buffer *cb)
{
	D3D12_RESOURCE_BARRIER *b;
	if (cb->num_barriers == PGS12_MAX_BARRIERS - 1)
		pgs12_flush_barriers(cb);
	b = &cb->barriers[cb->num_barriers++];
	memset(b, 0, sizeof(*b));
	return b;
}

static void pgs12_transition(pgs12_command_buffer *cb, ID3D12Resource *res, D3D12_RESOURCE_STATES before,
	D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER *b = pgs12_barrier(cb);
	b->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b->Transition.pResource = res;
	b->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b->Transition.StateBefore = before;
	b->Transition.StateAfter = after;
}

/* @res takes up memory that may have been another's until now */
static void pgs12_first_use(pgs12_command_buffer *cb, ID3D12Resource *res)
{
	D3D12_RESOURCE_BARRIER *b = pgs12_barrier(cb);
	b->Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
	b->Aliasing.pResourceAfter = res;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EndCommandBuffer(VkCommandBuffer buffer)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	pgs12_flush_barriers(cb);
	return SUCCEEDED(ID3D12GraphicsCommandList_Close(cb->list)) ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static unsigned pgs12_tracked_slot(const pgs12_command_buffer *cb, const pgs12_buffer *buffer)
{
	unsigned at = (unsigned)(((uint32_t)((uintptr_t)buffer >> 4)) * 2654435761u) >> 22;
	while (cb->tracked[at].generation == cb->generation && cb->tracked[at].buffer != buffer)
		at = (at + 1) & (PGS12_TRACKED_BUFFERS - 1);
	return at;
}

/* @buffer in @state for what the list does next. A buffer is in the common
 * state where a list begins, and its first use there needs no transition:
 * D3D12 promotes it. */
static void pgs12_need(pgs12_command_buffer *cb, pgs12_buffer *buffer, D3D12_RESOURCE_STATES state)
{
	unsigned at = pgs12_tracked_slot(cb, buffer);
	if (cb->tracked[at].generation != cb->generation)
	{
		if (cb->num_tracked == PGS12_TRACKED_BUFFERS - 1)
		{
			pgs12_refuse("a command buffer uses more buffers than a list tracks");
			return;
		}
		cb->tracked[at].buffer = buffer;
		cb->tracked[at].generation = cb->generation;
		cb->tracked[at].first = cb->tracked[at].state = state;
		cb->order[cb->num_tracked++] = (uint16_t)at;
		if (buffer->fresh)
			pgs12_first_use(cb, buffer->res);
		buffer->fresh = 0;
	}
	else if (cb->tracked[at].state != state)
	{
		if (cb->tracked[at].command == cb->command)
			pgs12_refuse("a buffer in two states for one command");
		pgs12_transition(cb, buffer->res, cb->tracked[at].state, state);
		cb->tracked[at].state = state;
		cb->serial++;
	}
	cb->tracked[at].command = cb->command;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint bind_point,
	VkPipeline pipeline)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
	cb->bound[point].pipeline = PGS12_PTR(pgs12_pipeline, pipeline);
	cb->bound[point].pipeline_dirty = 1;
	if (!point && cb->bound[0].pipeline)
		ID3D12GraphicsCommandList_OMSetBlendFactor(cb->list, cb->bound[0].pipeline->blend_constants);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint bind_point,
	VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count,
	const uint32_t *offsets)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
	uint32_t i;
	(void)layout;
	(void)offset_count;
	(void)offsets;
	for (i = 0; i < count && first + i < PGS12_MAX_SETS; i++)
	{
		cb->bound[point].sets[first + i] = PGS12_PTR(pgs12_set, sets[i]);
		cb->bound[point].dirty_sets |= 1u << (first + i);
	}
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdPushConstants(VkCommandBuffer buffer, VkPipelineLayout layout,
	VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *values)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	(void)layout;
	(void)stages;
	if (offset + size > PGS12_MAX_PUSH_BYTES)
		return;
	memcpy((uint8_t *)cb->push + offset, values, size);
	cb->bound[0].push_dirty = cb->bound[1].push_dirty = 1;
}

/* The buffers the sets bound at @point hold, each in the state the
 * pipeline's shaders read or write it in. */
static void pgs12_flush_needs(pgs12_command_buffer *cb, unsigned point)
{
	const pgs12_pipeline *p = cb->bound[point].pipeline;
	unsigned set, k;
	for (set = 0; set < p->layout->set_count; set++)
	{
		const pgs12_set *s = cb->bound[point].sets[set];
		for (k = 0; s && k < s->num_needs; k++)
			pgs12_need(cb, s->needs[k].buffer,
				p->read_only_set == (int)set && p->read_only_binding == (int)s->needs[k].binding ?
					PGS12_STATE_INDIRECT : s->needs[k].state);
	}
	cb->bound[point].needs_serial = cb->serial;
}

/* A buffer's address, set for draws (@point 0) or dispatches (1) */
static void pgs12_set_root(ID3D12GraphicsCommandList *list, unsigned point, unsigned type, UINT param,
	D3D12_GPU_VIRTUAL_ADDRESS va)
{
	switch (type)
	{
	case D3D12_ROOT_PARAMETER_TYPE_CBV:
		if (point)
			ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(list, param, va);
		else
			ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, param, va);
		break;
	case D3D12_ROOT_PARAMETER_TYPE_SRV:
		if (point)
			ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(list, param, va);
		else
			ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(list, param, va);
		break;
	default:
		if (point)
			ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, param, va);
		else
			ID3D12GraphicsCommandList_SetGraphicsRootUnorderedAccessView(list, param, va);
		break;
	}
}

/* What a draw (@point 0) or a dispatch (1) reads, set on the list: only
 * what changed since the last one. */
static int pgs12_flush(pgs12_command_buffer *cb, unsigned point)
{
	const pgs12_device *d = pgs12_dev;
	const pgs12_pipeline *p = cb->bound[point].pipeline;
	const pgs12_pipeline_layout *l;
	unsigned set;
	if (!p)
		return 0;
	cb->ops_buffer = NULL;
	l = p->layout;
	if (cb->bound[point].root_set != l)
	{
		if (point)
			ID3D12GraphicsCommandList_SetComputeRootSignature(cb->list, l->root);
		else
			ID3D12GraphicsCommandList_SetGraphicsRootSignature(cb->list, l->root);
		cb->bound[point].root_set = l;
		cb->bound[point].dirty_sets = (1u << PGS12_MAX_SETS) - 1u;
		cb->bound[point].push_dirty = 1;
	}
	if (cb->bound[point].pipeline_dirty || cb->bound[point].dirty_sets || cb->bound[point].needs_serial != cb->serial)
		pgs12_flush_needs(cb, point);
	if (cb->bound[point].pipeline_dirty)
	{
		ID3D12GraphicsCommandList_SetPipelineState(cb->list, p->state);
		/* (one pipeline state for both: the other's is to be set again) */
		cb->bound[point].pipeline_dirty = 0;
		cb->bound[!point].pipeline_dirty = 1;
	}
	for (set = 0; set < l->set_count; set++)
	{
		const pgs12_set *s = cb->bound[point].sets[set];
		D3D12_GPU_DESCRIPTOR_HANDLE h;
		uint32_t k;
		if (!s || !(cb->bound[point].dirty_sets & (1u << set)))
			continue;
		for (k = 0; l->param_roots[set] >= 0 && k < s->layout->root_count; k++)
			pgs12_set_root(cb->list, point, s->layout->root_types[k], (UINT)l->param_roots[set] + k, s->roots[k]);
		if (l->param_table[set] >= 0)
		{
			h.ptr = d->heap_gpu + (UINT64)s->base * d->heap_step;
			if (point)
				ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cb->list, (UINT)l->param_table[set], h);
			else
				ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cb->list, (UINT)l->param_table[set], h);
		}
		if (l->param_samplers[set] >= 0 && s->sampler_run >= 0)
		{
			h.ptr = d->sampler_gpu + (UINT64)s->sampler_run * d->sampler_step;
			if (point)
				ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cb->list, (UINT)l->param_samplers[set], h);
			else
				ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cb->list, (UINT)l->param_samplers[set], h);
		}
	}
	cb->bound[point].dirty_sets = 0;
	if (cb->bound[point].push_dirty && l->param_push >= 0)
	{
		if (point)
			ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(cb->list, (UINT)l->param_push, l->push_words,
				cb->push, 0);
		else
			ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(cb->list, (UINT)l->param_push, l->push_words,
				cb->push, 0);
	}
	cb->bound[point].push_dirty = 0;
	pgs12_flush_barriers(cb);
	return 1;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdDispatch(VkCommandBuffer buffer, uint32_t x, uint32_t y, uint32_t z)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	cb->command++;
	if (pgs12_flush(cb, 1))
		ID3D12GraphicsCommandList_Dispatch(cb->list, x, y, z);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdDispatchIndirect(VkCommandBuffer buffer, VkBuffer arguments,
	VkDeviceSize offset)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	pgs12_buffer *b = PGS12_PTR(pgs12_buffer, arguments);
	cb->command++;
	pgs12_need(cb, b, PGS12_STATE_INDIRECT);
	if (pgs12_flush(cb, 1))
		ID3D12GraphicsCommandList_ExecuteIndirect(cb->list, pgs12_dev->dispatch_signature, 1, b->res, offset, NULL, 0);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instances,
	uint32_t first_vertex, uint32_t first_instance)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	cb->command++;
	if (pgs12_flush(cb, 0))
		ID3D12GraphicsCommandList_DrawInstanced(cb->list, vertices, instances, first_vertex, first_instance);
}

/* --- fills and copies --------------------------------------------------------- */

/* (gs/shaders/buffer_ops.comp: @source UINT32_MAX for a fill with @value;
 * all in bytes, whole words) */
static void pgs12_buffer_op(pgs12_command_buffer *cb, pgs12_buffer *b, UINT64 destination, UINT64 source, UINT64 size,
	uint32_t value)
{
	const uint32_t most = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION * 256u;
	uint32_t words = (uint32_t)(size / 4);
	uint32_t push[4];
	cb->command++;
	pgs12_need(cb, b, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	pgs12_flush_barriers(cb);
	if (!cb->ops_buffer)
	{
		ID3D12GraphicsCommandList_SetComputeRootSignature(cb->list, pgs12_dev->ops_root);
		ID3D12GraphicsCommandList_SetPipelineState(cb->list, pgs12_dev->ops_pipeline);
		/* what the renderer had bound is to be set again */
		cb->bound[1].root_set = NULL;
		cb->bound[0].pipeline_dirty = cb->bound[1].pipeline_dirty = 1;
	}
	if (cb->ops_buffer != b)
		ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(cb->list, 1, b->va);
	cb->ops_buffer = b;
	push[0] = (uint32_t)(destination / 4);
	push[1] = source == ~(UINT64)0 ? 0xffffffffu : (uint32_t)(source / 4);
	push[3] = value;
	while (words)
	{
		push[2] = words < most ? words : most;
		ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(cb->list, 0, 4, push, 0);
		ID3D12GraphicsCommandList_Dispatch(cb->list, (push[2] + 255) / 256, 1, 1);
		words -= push[2];
		push[0] += push[2];
		if (push[1] != 0xffffffffu)
			push[1] += push[2];
	}
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdCopyBuffer(VkCommandBuffer buffer, VkBuffer source, VkBuffer destination,
	uint32_t count, const VkBufferCopy *regions)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	pgs12_buffer *src = PGS12_PTR(pgs12_buffer, source), *dst = PGS12_PTR(pgs12_buffer, destination);
	uint32_t i;
	if (src == dst)
	{
		for (i = 0; i < count; i++)
			pgs12_buffer_op(cb, dst, regions[i].dstOffset, regions[i].srcOffset, regions[i].size, 0);
		return;
	}
	cb->command++;
	pgs12_need(cb, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
	pgs12_need(cb, dst, D3D12_RESOURCE_STATE_COPY_DEST);
	pgs12_flush_barriers(cb);
	for (i = 0; i < count; i++)
		ID3D12GraphicsCommandList_CopyBufferRegion(cb->list, dst->res, regions[i].dstOffset, src->res,
			regions[i].srcOffset, regions[i].size);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdFillBuffer(VkCommandBuffer buffer, VkBuffer destination,
	VkDeviceSize offset, VkDeviceSize size, uint32_t value)
{
	pgs12_buffer *dst = PGS12_PTR(pgs12_buffer, destination);
	if (size == VK_WHOLE_SIZE)
		size = dst->size - offset;
	pgs12_buffer_op(PGS12_PTR(pgs12_command_buffer, buffer), dst, offset, ~(UINT64)0, size, value);
}

static void pgs12_subresource(D3D12_TEXTURE_COPY_LOCATION *at, const pgs12_image *image,
	const VkImageSubresourceLayers *layers, uint32_t layer)
{
	memset(at, 0, sizeof(*at));
	at->pResource = image->res;
	at->Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	at->SubresourceIndex = layers->mipLevel + (layers->baseArrayLayer + layer) * image->levels;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdCopyImage(VkCommandBuffer buffer, VkImage source, VkImageLayout source_layout,
	VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageCopy *regions)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	uint32_t i, layer;
	(void)source_layout;
	(void)destination_layout;
	pgs12_flush_barriers(cb);
	for (i = 0; i < count; i++)
		for (layer = 0; layer < regions[i].srcSubresource.layerCount; layer++)
		{
			D3D12_TEXTURE_COPY_LOCATION from, to;
			D3D12_BOX box;
			pgs12_subresource(&from, PGS12_PTR(pgs12_image, source), &regions[i].srcSubresource, layer);
			pgs12_subresource(&to, PGS12_PTR(pgs12_image, destination), &regions[i].dstSubresource, layer);
			box.left = (UINT)regions[i].srcOffset.x;
			box.top = (UINT)regions[i].srcOffset.y;
			box.front = 0;
			box.right = box.left + regions[i].extent.width;
			box.bottom = box.top + regions[i].extent.height;
			box.back = 1;
			ID3D12GraphicsCommandList_CopyTextureRegion(cb->list, &to, (UINT)regions[i].dstOffset.x,
				(UINT)regions[i].dstOffset.y, 0, &from, &box);
		}
}

/* (the phase LUT and the blank texture: rows of whole 256 bytes, or one
 * row) */
static VKAPI_ATTR void VKAPI_CALL pgs12_CmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer source,
	VkImage destination, VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	pgs12_buffer *src = PGS12_PTR(pgs12_buffer, source);
	pgs12_image *dst = PGS12_PTR(pgs12_image, destination);
	const uint32_t bytes = dst->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? 4 : 8;
	uint32_t i;
	(void)layout;
	cb->command++;
	pgs12_need(cb, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
	pgs12_flush_barriers(cb);
	for (i = 0; i < count; i++)
	{
		const VkBufferImageCopy *r = &regions[i];
		const uint32_t pitch = (r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width) * bytes;
		D3D12_TEXTURE_COPY_LOCATION from, to;
		if ((r->bufferOffset & (D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1)) ||
			(r->imageExtent.height > 1 && (pitch & (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1))))
		{
			pgs12_refuse("an image's texels at a place in a buffer D3D12 does not copy from");
			continue;
		}
		pgs12_subresource(&to, dst, &r->imageSubresource, 0);
		memset(&from, 0, sizeof(from));
		from.pResource = src->res;
		from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		from.PlacedFootprint.Offset = r->bufferOffset;
		from.PlacedFootprint.Footprint.Format = dst->desc.Format;
		from.PlacedFootprint.Footprint.Width = r->imageExtent.width;
		from.PlacedFootprint.Footprint.Height = r->imageExtent.height;
		from.PlacedFootprint.Footprint.Depth = 1;
		from.PlacedFootprint.Footprint.RowPitch =
			(pitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
		ID3D12GraphicsCommandList_CopyTextureRegion(cb->list, &to, (UINT)r->imageOffset.x, (UINT)r->imageOffset.y, 0,
			&from, NULL);
	}
}

/* --- barriers ------------------------------------------------------------------- */

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdPipelineBarrier2(VkCommandBuffer buffer, const VkDependencyInfo *info)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	uint32_t i;
	/* What a later dispatch reads of an earlier one's writes: D3D12 orders
	 * the two where it is told to, for every UAV at once. What a copy reads
	 * or writes changes state, which orders it. */
	if (info->memoryBarrierCount || info->bufferMemoryBarrierCount)
		cb->uav_barrier = 1;
	for (i = 0; i < info->imageMemoryBarrierCount; i++)
	{
		const VkImageMemoryBarrier2 *from = &info->pImageMemoryBarriers[i];
		pgs12_image *image = PGS12_PTR(pgs12_image, from->image);
		const D3D12_RESOURCE_STATES before = pgs12_layout_state(image, from->oldLayout);
		const D3D12_RESOURCE_STATES after = pgs12_layout_state(image, from->newLayout);
		const int fresh = image->fresh;
		if (fresh)
			pgs12_first_use(cb, image->res);
		image->fresh = 0;
		if (before != after)
			pgs12_transition(cb, image->res, before, after);
		else if (after == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && !fresh)
			cb->uav_barrier = 1;
		image->state = after;
	}
}

/* --- render passes ---------------------------------------------------------------- */

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2 *info,
	const VkAllocationCallbacks *alloc, VkRenderPass *pass)
{
	pgs12_render_pass *p;
	unsigned bytes;
	(void)device;
	(void)alloc;
	if (info->subpassCount != 1 || info->attachmentCount != 1 || info->pSubpasses->colorAttachmentCount != 1)
	{
		pgs12_refuse("a render pass of a kind not known here");
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	p = (pgs12_render_pass *)calloc(1, sizeof(*p));
	if (!p)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	p->format = pgs12_format(info->pAttachments->format, &bytes);
	p->load = info->pAttachments->loadOp;
	*pass = PGS12_HANDLE(VkRenderPass, p);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyRenderPass(VkDevice device, VkRenderPass pass,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_render_pass, pass));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkFramebuffer *framebuffer)
{
	pgs12_framebuffer *f = (pgs12_framebuffer *)calloc(1, sizeof(*f));
	(void)device;
	(void)alloc;
	if (!f || info->attachmentCount != 1)
	{
		free(f);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	f->view = PGS12_PTR(pgs12_image_view, info->pAttachments[0]);
	f->width = info->width;
	f->height = info->height;
	*framebuffer = PGS12_HANDLE(VkFramebuffer, f);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer,
	const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_framebuffer, framebuffer));
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo *info,
	VkSubpassContents contents)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	const pgs12_render_pass *p = PGS12_PTR(pgs12_render_pass, info->renderPass);
	const pgs12_framebuffer *f = PGS12_PTR(pgs12_framebuffer, info->framebuffer);
	const D3D12_CPU_DESCRIPTOR_HANDLE target = pgs12_target_at(pgs12_dev, f->view->target);
	(void)contents;
	/* (the renderer has moved the image to where it is drawn to) */
	pgs12_flush_barriers(cb);
	/* What it held is thrown away or written over: which a resource placed
	 * where another was needs before it is drawn to. */
	if (p->load == VK_ATTACHMENT_LOAD_OP_CLEAR && info->clearValueCount)
		ID3D12GraphicsCommandList_ClearRenderTargetView(cb->list, target, info->pClearValues[0].color.float32, 0, NULL);
	else if (p->load == VK_ATTACHMENT_LOAD_OP_DONT_CARE)
		ID3D12GraphicsCommandList_DiscardResource(cb->list, f->view->image->res, NULL);
	ID3D12GraphicsCommandList_OMSetRenderTargets(cb->list, 1, &target, FALSE, NULL);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdEndRenderPass(VkCommandBuffer buffer)
{
	(void)buffer;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdSetViewport(VkCommandBuffer buffer, uint32_t first, uint32_t count,
	const VkViewport *viewports)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	D3D12_VIEWPORT v;
	if (first || !count)
		return;
	v.TopLeftX = viewports->x;
	v.TopLeftY = viewports->y;
	v.Width = viewports->width;
	v.Height = viewports->height;
	v.MinDepth = viewports->minDepth;
	v.MaxDepth = viewports->maxDepth;
	ID3D12GraphicsCommandList_RSSetViewports(cb->list, 1, &v);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdSetScissor(VkCommandBuffer buffer, uint32_t first, uint32_t count,
	const VkRect2D *scissors)
{
	pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, buffer);
	D3D12_RECT r;
	if (first || !count)
		return;
	r.left = scissors->offset.x;
	r.top = scissors->offset.y;
	r.right = scissors->offset.x + (LONG)scissors->extent.width;
	r.bottom = scissors->offset.y + (LONG)scissors->extent.height;
	ID3D12GraphicsCommandList_RSSetScissorRects(cb->list, 1, &r);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_CmdSetBlendConstants(VkCommandBuffer buffer, const float constants[4])
{
	ID3D12GraphicsCommandList_OMSetBlendFactor(PGS12_PTR(pgs12_command_buffer, buffer)->list, constants);
}

/* --- semaphores, fences and the queue ------------------------------------------------ */

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkSemaphore *semaphore)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	pgs12_semaphore *s = (pgs12_semaphore *)calloc(1, sizeof(*s));
	const VkBaseInStructure *next;
	(void)alloc;
	if (!s)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	for (next = (const VkBaseInStructure *)info->pNext; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO &&
			((const VkSemaphoreTypeCreateInfo *)next)->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE &&
			FAILED(ID3D12Device_CreateFence(d->dev, ((const VkSemaphoreTypeCreateInfo *)next)->initialValue,
				D3D12_FENCE_FLAG_NONE, &pgs12_iid_fence, (void **)&s->fence)))
		{
			free(s);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}
	*semaphore = PGS12_HANDLE(VkSemaphore, s);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroySemaphore(VkDevice device, VkSemaphore semaphore,
	const VkAllocationCallbacks *alloc)
{
	pgs12_semaphore *s = PGS12_PTR(pgs12_semaphore, semaphore);
	(void)device;
	(void)alloc;
	if (!s)
		return;
	pgs12_release(s->fence);
	free(s);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_GetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore,
	uint64_t *value)
{
	(void)device;
	*value = ID3D12Fence_GetCompletedValue(PGS12_PTR(pgs12_semaphore, semaphore)->fence);
	/* (what a fence of a removed device says) */
	return *value == ~(uint64_t)0 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

/* A wait on the fence itself: with no event D3D12 returns once the value
 * is reached. */
static VkResult pgs12_wait(ID3D12Fence *fence, UINT64 value)
{
	return SUCCEEDED(ID3D12Fence_SetEventOnCompletion(fence, value, NULL)) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

/* (all of them; a timeout of zero asks, any other waits however long) */
static VKAPI_ATTR VkResult VKAPI_CALL pgs12_WaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *info,
	uint64_t timeout)
{
	uint32_t i;
	(void)device;
	for (i = 0; i < info->semaphoreCount; i++)
	{
		ID3D12Fence *fence = PGS12_PTR(pgs12_semaphore, info->pSemaphores[i])->fence;
		if (!fence || ID3D12Fence_GetCompletedValue(fence) >= info->pValues[i])
			continue;
		if (!timeout)
			return VK_TIMEOUT;
		if (pgs12_wait(fence, info->pValues[i]) != VK_SUCCESS)
			return VK_ERROR_DEVICE_LOST;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateFence(VkDevice device, const VkFenceCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkFence *fence)
{
	pgs12_fence *f = (pgs12_fence *)calloc(1, sizeof(*f));
	(void)device;
	(void)alloc;
	if (!f)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	f->signalled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
	*fence = PGS12_HANDLE(VkFence, f);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
	free(PGS12_PTR(pgs12_fence, fence));
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_ResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
	uint32_t i;
	(void)device;
	for (i = 0; i < count; i++)
		memset(PGS12_PTR(pgs12_fence, fences[i]), 0, sizeof(pgs12_fence));
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_WaitForFences(VkDevice device, uint32_t count, const VkFence *fences,
	VkBool32 all, uint64_t timeout)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	uint32_t i;
	(void)all;
	for (i = 0; i < count; i++)
	{
		pgs12_fence *f = PGS12_PTR(pgs12_fence, fences[i]);
		if (f->signalled)
			continue;
		if (!f->value || ID3D12Fence_GetCompletedValue(d->fence) < f->value)
		{
			if (!timeout || !f->value)
				return VK_TIMEOUT;
			if (pgs12_wait(d->fence, f->value) != VK_SUCCESS)
				return VK_ERROR_DEVICE_LOST;
		}
		f->signalled = 1;
	}
	return VK_SUCCESS;
}

/* Whether @cb can follow @lists in one ExecuteCommandLists call, where no
 * buffer goes back to the common state between them: each one it uses is
 * left, by the last of them to use it, in the state it takes it up in. */
static int pgs12_follows(pgs12_command_buffer *const *lists, unsigned count, const pgs12_command_buffer *cb)
{
	unsigned i, k;
	for (i = 0; i < cb->num_tracked; i++)
	{
		const unsigned at = cb->order[i];
		for (k = count; k--;)
		{
			const unsigned there = pgs12_tracked_slot(lists[k], cb->tracked[at].buffer);
			if (lists[k]->tracked[there].generation != lists[k]->generation)
				continue;
			if (lists[k]->tracked[there].state != cb->tracked[at].first)
				return 0;
			break;
		}
	}
	return 1;
}

static void pgs12_execute(pgs12_device *d, pgs12_command_buffer *const *lists, unsigned count)
{
	ID3D12CommandList *run[PGS12_MAX_LISTS];
	unsigned i;
	if (!count)
		return;
	for (i = 0; i < count; i++)
		run[i] = (ID3D12CommandList *)lists[i]->list;
	ID3D12CommandQueue_ExecuteCommandLists(d->queue, count, run);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits,
	VkFence fence)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, queue);
	pgs12_command_buffer *lists[PGS12_MAX_LISTS];
	unsigned num_lists = 0;
	uint32_t i, k;
	for (i = 0; i < count; i++)
	{
		/* (nothing to wait on: the one queue runs what it is given in the
		 * order it is given it) */
		for (k = 0; k < submits[i].commandBufferInfoCount; k++)
		{
			pgs12_command_buffer *cb = PGS12_PTR(pgs12_command_buffer, submits[i].pCommandBufferInfos[k].commandBuffer);
			if (num_lists == PGS12_MAX_LISTS || !pgs12_follows(lists, num_lists, cb))
			{
				pgs12_execute(d, lists, num_lists);
				num_lists = 0;
			}
			lists[num_lists++] = cb;
		}
		for (k = 0; k < submits[i].signalSemaphoreInfoCount; k++)
		{
			const VkSemaphoreSubmitInfo *signal = &submits[i].pSignalSemaphoreInfos[k];
			ID3D12Fence *f = PGS12_PTR(pgs12_semaphore, signal->semaphore)->fence;
			if (!f)
				continue;
			pgs12_execute(d, lists, num_lists);
			num_lists = 0;
			if (FAILED(ID3D12CommandQueue_Signal(d->queue, f, signal->value)))
				return VK_ERROR_DEVICE_LOST;
		}
	}
	pgs12_execute(d, lists, num_lists);
	if (fence)
	{
		pgs12_fence *f = PGS12_PTR(pgs12_fence, fence);
		f->value = ++d->submitted;
		f->signalled = 0;
		if (FAILED(ID3D12CommandQueue_Signal(d->queue, d->fence, f->value)))
			return VK_ERROR_DEVICE_LOST;
	}
	return VK_SUCCESS;
}

struct ID3D12Fence *pgs12_signal(uint64_t *value)
{
	pgs12_device *d = pgs12_dev;
	*value = ++d->submitted;
	if (FAILED(ID3D12CommandQueue_Signal(d->queue, d->fence, d->submitted)))
		return NULL;
	return (struct ID3D12Fence *)d->fence;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_DeviceWaitIdle(VkDevice device)
{
	pgs12_device *d = PGS12_PTR(pgs12_device, device);
	uint64_t value;
	if (!pgs12_signal(&value))
		return VK_ERROR_DEVICE_LOST;
	if (ID3D12Fence_GetCompletedValue(d->fence) >= value)
		return VK_SUCCESS;
	return pgs12_wait(d->fence, value);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
	(void)family;
	(void)index;
	/* (the one queue is the device: both are the frontend's) */
	*queue = (VkQueue)device;
}

/* --- the device ------------------------------------------------------------------------ */

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumerateInstanceVersion(uint32_t *version)
{
	*version = VK_API_VERSION_1_1;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
	VkExtensionProperties *props)
{
	(void)layer;
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumerateInstanceLayerProperties(uint32_t *count, VkLayerProperties *props)
{
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateInstance(const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkInstance *instance)
{
	(void)info;
	(void)alloc;
	*instance = (VkInstance)pgs12_dev;
	return pgs12_dev ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

/* (pgs12_close's to do) */
static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
	(void)instance;
	(void)alloc;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
	(void)device;
	(void)alloc;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
	VkPhysicalDevice *gpus)
{
	if (gpus && *count)
		gpus[0] = (VkPhysicalDevice)instance;
	*count = 1;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkDevice *device)
{
	(void)info;
	(void)alloc;
	*device = (VkDevice)gpu;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceProperties(VkPhysicalDevice gpu,
	VkPhysicalDeviceProperties *props)
{
	*props = PGS12_PTR(pgs12_device, gpu)->props;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceProperties2(VkPhysicalDevice gpu,
	VkPhysicalDeviceProperties2 *props)
{
	const pgs12_device *d = PGS12_PTR(pgs12_device, gpu);
	VkBaseOutStructure *next;
	props->properties = d->props;
	for (next = (VkBaseOutStructure *)props->pNext; next; next = next->pNext)
	{
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES)
		{
			VkPhysicalDeviceSubgroupProperties *p = (VkPhysicalDeviceSubgroupProperties *)next;
			p->subgroupSize = d->wave_max;
			p->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
			p->supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT |
				VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
				VK_SUBGROUP_FEATURE_QUAD_BIT;
		}
		else if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES)
		{
			VkPhysicalDeviceSubgroupSizeControlProperties *p = (VkPhysicalDeviceSubgroupSizeControlProperties *)next;
			p->minSubgroupSize = d->wave_min;
			p->maxSubgroupSize = d->wave_max;
			p->maxComputeWorkgroupSubgroups = D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP / d->wave_min;
			p->requiredSubgroupSizeStages = VK_SHADER_STAGE_COMPUTE_BIT;
		}
	}
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceFeatures(VkPhysicalDevice gpu,
	VkPhysicalDeviceFeatures *features)
{
	memset(features, 0, sizeof(*features));
	features->vertexPipelineStoresAndAtomics = VK_TRUE;
	features->fragmentStoresAndAtomics = VK_TRUE;
	features->shaderStorageImageExtendedFormats = VK_TRUE;
	features->shaderStorageImageWriteWithoutFormat = VK_TRUE;
	features->shaderSampledImageArrayDynamicIndexing = VK_TRUE;
	features->shaderInt64 = VK_TRUE;
	/* (what the 16-bit builds of the shaders are chosen by) */
	features->shaderInt16 = PGS12_PTR(pgs12_device, gpu)->native_16bit ? VK_TRUE : VK_FALSE;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceFeatures2(VkPhysicalDevice gpu,
	VkPhysicalDeviceFeatures2 *features)
{
	const pgs12_device *d = PGS12_PTR(pgs12_device, gpu);
	VkBaseOutStructure *next;
	pgs12_GetPhysicalDeviceFeatures(gpu, &features->features);
	for (next = (VkBaseOutStructure *)features->pNext; next; next = next->pNext)
		switch ((int)next->sType)
		{
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
			((VkPhysicalDevice16BitStorageFeatures *)next)->storageBuffer16BitAccess = d->native_16bit ? VK_TRUE : VK_FALSE;
			break;
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES:
			/* (the compiler made 8-bit accesses wider ones) */
			((VkPhysicalDevice8BitStorageFeatures *)next)->storageBuffer8BitAccess = VK_TRUE;
			break;
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
			((VkPhysicalDeviceDescriptorIndexingFeatures *)next)->runtimeDescriptorArray = VK_TRUE;
			((VkPhysicalDeviceDescriptorIndexingFeatures *)next)->shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
			((VkPhysicalDeviceDescriptorIndexingFeatures *)next)->descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
			((VkPhysicalDeviceDescriptorIndexingFeatures *)next)->descriptorBindingPartiallyBound = VK_TRUE;
			((VkPhysicalDeviceDescriptorIndexingFeatures *)next)->descriptorBindingVariableDescriptorCount = VK_TRUE;
			break;
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
			((VkPhysicalDeviceTimelineSemaphoreFeatures *)next)->timelineSemaphore = VK_TRUE;
			break;
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES:
			((VkPhysicalDeviceSubgroupSizeControlFeatures *)next)->subgroupSizeControl = VK_TRUE;
			((VkPhysicalDeviceSubgroupSizeControlFeatures *)next)->computeFullSubgroups = VK_TRUE;
			break;
		case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
			((VkPhysicalDeviceSynchronization2Features *)next)->synchronization2 = VK_TRUE;
			break;
		default:
			break;
		}
}

/* (one family of one queue) */
static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice gpu, uint32_t *count,
	VkQueueFamilyProperties *families)
{
	(void)gpu;
	if (families && *count)
	{
		memset(families, 0, sizeof(*families));
		families->queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
		families->queueCount = 1;
		families->minImageTransferGranularity.width = 1;
		families->minImageTransferGranularity.height = 1;
		families->minImageTransferGranularity.depth = 1;
	}
	*count = 1;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice gpu, uint32_t *count,
	VkQueueFamilyProperties2 *families)
{
	pgs12_GetPhysicalDeviceQueueFamilyProperties(gpu, count, families ? &families->queueFamilyProperties : NULL);
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceFormatProperties(VkPhysicalDevice gpu, VkFormat format,
	VkFormatProperties *props)
{
	unsigned bytes;
	(void)gpu;
	memset(props, 0, sizeof(*props));
	pgs12_format(format, &bytes);
	if (!bytes)
		return;
	props->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
		VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	if (format == VK_FORMAT_R8G8B8A8_UNORM)
		props->optimalTilingFeatures |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	/* (render targets D3D12 has everywhere, blending included) */
	else if (format != VK_FORMAT_R32G32_UINT)
		props->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
			VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
}

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice gpu, VkFormat format,
	VkFormatProperties2 *props)
{
	pgs12_GetPhysicalDeviceFormatProperties(gpu, format, &props->formatProperties);
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice gpu,
	VkFormat format, VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
	VkImageFormatProperties *props)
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

static VKAPI_ATTR void VKAPI_CALL pgs12_GetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice gpu,
	VkFormat format, VkImageType type, VkSampleCountFlagBits samples, VkImageUsageFlags usage, VkImageTiling tiling,
	uint32_t *count, VkSparseImageFormatProperties *props)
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

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumerateDeviceLayerProperties(VkPhysicalDevice gpu, uint32_t *count,
	VkLayerProperties *props)
{
	(void)gpu;
	(void)props;
	*count = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pgs12_EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer,
	uint32_t *count, VkExtensionProperties *props)
{
	/* (the last where the waves are of more than one size) */
	static const char *const names[] = { VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
		VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
		VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_8BIT_STORAGE_EXTENSION_NAME,
		VK_EXT_MEMORY_BUDGET_EXTENSION_NAME, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME };
	const pgs12_device *d = PGS12_PTR(pgs12_device, gpu);
	const uint32_t have = (uint32_t)(sizeof(names) / sizeof(names[0])) - (d->wave_class != PGS_DXIL_WAVE_ANY);
	uint32_t i;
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

/* A buffer as the renderer's are, made in a GPU upload heap and mapped */
static int pgs12_upload_heap_works(pgs12_device *d)
{
	D3D12_HEAP_DESC desc;
	D3D12_RESOURCE_DESC buffer;
	ID3D12Heap *heap = NULL;
	ID3D12Resource *res = NULL;
	void *at = NULL;
	int works;
	memset(&desc, 0, sizeof(desc));
	desc.SizeInBytes = PGS12_PLACEMENT;
	desc.Alignment = PGS12_PLACEMENT;
	desc.Properties.Type = PGS12_HEAP_TYPE_GPU_UPLOAD;
	desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
	pgs12_buffer_desc(&buffer, PGS12_PLACEMENT, 1);
	works = SUCCEEDED(ID3D12Device_CreateHeap(d->dev, &desc, &pgs12_iid_heap, (void **)&heap)) &&
		SUCCEEDED(ID3D12Device_CreatePlacedResource(d->dev, heap, 0, &buffer, D3D12_RESOURCE_STATE_COMMON, NULL,
			&pgs12_iid_resource, (void **)&res)) &&
		SUCCEEDED(ID3D12Resource_Map(res, 0, NULL, &at)) && at;
	if (at)
		ID3D12Resource_Unmap(res, 0, NULL);
	pgs12_release(res);
	pgs12_release(heap);
	return works;
}

/* The waves, 16-bit operations and resource binding the bank's shaders and
 * the renderer need. */
static int pgs12_device_features(pgs12_device *d)
{
	D3D12_FEATURE_DATA_D3D12_OPTIONS options;
	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1;
	D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4;
	D3D12_FEATURE_DATA_ARCHITECTURE architecture;
	D3D12_FEATURE_DATA_SHADER_MODEL model;
	D3D12_FEATURE_DATA_ROOT_SIGNATURE root;
	HMODULE runtime;
	pgs12_options16 options16;
	static const unsigned models[4] = { 0x66, 0x65, 0x62, 0x60 };
	unsigned i, highest = 0;

	memset(&options, 0, sizeof(options));
	memset(&options1, 0, sizeof(options1));
	memset(&options4, 0, sizeof(options4));
	memset(&architecture, 0, sizeof(architecture));
	ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
	ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1));
	ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_D3D12_OPTIONS4, &options4, sizeof(options4));
	ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture));
	/* (a runtime refuses a model it does not know: the next one asked) */
	for (i = 0; i < 4 && !highest; i++)
	{
		model.HighestShaderModel = (D3D_SHADER_MODEL)models[i];
		if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))))
			highest = (unsigned)model.HighestShaderModel;
	}
	d->uma = architecture.UMA && architecture.CacheCoherentUMA;
	/* (asked of the runtime by name: Windows 10's first had none) */
	root.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
	runtime = GetModuleHandleA("d3d12.dll");
	if (runtime && SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_ROOT_SIGNATURE, &root,
			sizeof(root))) && root.HighestVersion >= D3D_ROOT_SIGNATURE_VERSION_1_1)
		d->serialize_root = (PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE)GetProcAddress(runtime,
			"D3D12SerializeVersionedRootSignature");
	memset(&options16, 0, sizeof(options16));
	d->upload_heap = !d->uma &&
		SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, PGS12_FEATURE_OPTIONS16, &options16, sizeof(options16))) &&
		options16.gpu_upload_heap && pgs12_upload_heap_works(d);
	d->native_16bit = options4.Native16BitShaderOpsSupported && highest >= 0x62;
	d->wave_min = options1.WaveLaneCountMin;
	d->wave_max = options1.WaveLaneCountMax;
	if (options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2 || highest < 0x60 || !options1.WaveOps ||
		!options1.Int64ShaderOps || !d->wave_min)
	{
		pgs_log(3, "D3D12: this device has not got what paraLLEl-GS needs: resource binding tier 2 (%u), "
		           "shader model 6.0 (%x), wave operations (%u) and 64-bit integers (%u).\n",
		        (unsigned)options.ResourceBindingTier, highest, (unsigned)options1.WaveOps,
		        (unsigned)options1.Int64ShaderOps);
		return 0;
	}
	if (d->wave_min == d->wave_max)
		d->wave_class = d->wave_max == 32 ? PGS_DXIL_WAVE_FIXED_32 : d->wave_max == 64 ? PGS_DXIL_WAVE_FIXED_64 :
		                d->wave_max == 8  ? PGS_DXIL_WAVE_FIXED_8 : d->wave_max == 16 ? PGS_DXIL_WAVE_FIXED_16 :
		                                    PGS_DXIL_WAVE_ANY;
	else if (d->native_16bit && highest >= 0x66 && d->wave_max >= 32 && d->wave_min <= 32)
		d->wave_class = PGS_DXIL_WAVE_ANY;
	else
		d->wave_class = PGS_DXIL_WAVE_ANY + 0xffu;
	if (d->wave_class > PGS_DXIL_WAVE_FIXED_16 || (d->wave_min == d->wave_max && d->wave_class == PGS_DXIL_WAVE_ANY))
	{
		pgs_log(3, "D3D12: waves of %u to %u lanes on shader model %x: no shaders for this device.\n",
		        (unsigned)d->wave_min, (unsigned)d->wave_max, highest);
		return 0;
	}
	return 1;
}

/* The adapter the device is of: its name, ids and memory. Without it, two
 * gigabytes of each are taken to be there. */
static void pgs12_device_adapter(pgs12_device *d)
{
	pgs12_adapter_luid_fn adapter_luid;
	IDXGIFactory4 *factory = NULL;
	DXGI_ADAPTER_DESC1 desc;
	LUID luid;
	unsigned i;

	d->local_memory = d->shared_memory = (UINT64)1 << 31;
	strcpy(d->props.deviceName, "D3D12");
	memcpy(&adapter_luid, &d->dev->lpVtbl->GetAdapterLuid, sizeof(adapter_luid));
	adapter_luid(d->dev, &luid);
	if (FAILED(CreateDXGIFactory2(0, &pgs12_iid_factory4, (void **)&factory)))
		return;
	if (FAILED(IDXGIFactory4_EnumAdapterByLuid(factory, luid, &pgs12_iid_adapter3, (void **)&d->adapter)))
		d->adapter = NULL;
	IDXGIFactory4_Release(factory);
	if (!d->adapter || FAILED(IDXGIAdapter3_GetDesc1(d->adapter, &desc)))
		return;
	if (desc.DedicatedVideoMemory)
		d->local_memory = desc.DedicatedVideoMemory;
	if (desc.SharedSystemMemory)
		d->shared_memory = desc.SharedSystemMemory;
	if (d->uma)
		d->local_memory = desc.DedicatedVideoMemory + desc.SharedSystemMemory;
	d->props.vendorID = desc.VendorId;
	d->props.deviceID = desc.DeviceId;
	for (i = 0; i < 127 && desc.Description[i]; i++)
		d->props.deviceName[i] = desc.Description[i] < 128 ? (char)desc.Description[i] : '?';
	d->props.deviceName[i] = '\0';
}

static void pgs12_device_limits(pgs12_device *d)
{
	VkPhysicalDeviceLimits *l = &d->props.limits;
	const uint32_t bank[4] = { PGS_DXIL_BANK_RAW_SIZE, PGS_DXIL_BANK_ENTRIES, 0, 1 };
	d->props.apiVersion = VK_API_VERSION_1_1;
	d->props.driverVersion = 1;
	d->props.deviceType = d->uma ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
	/* (the pipeline library knows its driver and adapter itself) */
	memcpy(d->props.pipelineCacheUUID, bank, sizeof(bank));
	memcpy(&d->props.pipelineCacheUUID[8], &d->props.deviceID, 4);
	l->maxImageDimension2D = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
	l->maxImageArrayLayers = D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;
	l->maxTexelBufferElements = 1u << D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;
	l->maxUniformBufferRange = D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16;
	/* The 2^27 elements a buffer's view may have are a typed or structured
	 * one's; a storage buffer's is raw, and those go to 2 GB. (Qualcomm's
	 * take 512 MB; under its PCI and ACPI ids.) */
	l->maxStorageBufferRange = d->props.vendorID == 0x17cb || d->props.vendorID == 0x5143 ||
		d->props.vendorID == 0x4d4f4351 ? 1u << 29 : 1u << 31;
	l->maxPushConstantsSize = PGS12_MAX_PUSH_BYTES;
	l->maxBoundDescriptorSets = PGS12_MAX_SETS;
	l->maxComputeSharedMemorySize = D3D12_CS_TGSM_REGISTER_COUNT * 4;
	l->maxComputeWorkGroupCount[0] = l->maxComputeWorkGroupCount[1] = l->maxComputeWorkGroupCount[2] =
		D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
	l->maxComputeWorkGroupInvocations = D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;
	l->maxComputeWorkGroupSize[0] = D3D12_CS_THREAD_GROUP_MAX_X;
	l->maxComputeWorkGroupSize[1] = D3D12_CS_THREAD_GROUP_MAX_Y;
	l->maxComputeWorkGroupSize[2] = D3D12_CS_THREAD_GROUP_MAX_Z;
	l->maxColorAttachments = 8;
	l->minMemoryMapAlignment = 64;
	l->minTexelBufferOffsetAlignment = 16;
	l->minUniformBufferOffsetAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
	l->minStorageBufferOffsetAlignment = D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT;
	l->optimalBufferCopyOffsetAlignment = 16;
	l->optimalBufferCopyRowPitchAlignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
	l->nonCoherentAtomSize = 64;
	l->maxSamplerAnisotropy = 1.0f;
}

static int pgs12_descriptor_heap(pgs12_device *d, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count,
	ID3D12DescriptorHeap **heap, SIZE_T *cpu, UINT64 *gpu, UINT *step)
{
	D3D12_DESCRIPTOR_HEAP_DESC desc;
	pgs12_cpu_start_fn cpu_start;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu_at;
	memset(&desc, 0, sizeof(desc));
	desc.Type = type;
	desc.NumDescriptors = count;
	desc.Flags = gpu ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
	if (FAILED(ID3D12Device_CreateDescriptorHeap(d->dev, &desc, &pgs12_iid_descriptor_heap, (void **)heap)))
		return 0;
	memcpy(&cpu_start, &(*heap)->lpVtbl->GetCPUDescriptorHandleForHeapStart, sizeof(cpu_start));
	cpu_start(*heap, &cpu_at);
	*cpu = cpu_at.ptr;
	if (gpu)
	{
		pgs12_gpu_start_fn gpu_start;
		D3D12_GPU_DESCRIPTOR_HANDLE gpu_at;
		memcpy(&gpu_start, &(*heap)->lpVtbl->GetGPUDescriptorHandleForHeapStart, sizeof(gpu_start));
		gpu_start(*heap, &gpu_at);
		*gpu = gpu_at.ptr;
	}
	*step = ID3D12Device_GetDescriptorHandleIncrementSize(d->dev, type);
	return 1;
}

/* What fills, and copies within one buffer, are dispatched with */
static int pgs12_device_ops(pgs12_device *d)
{
	const pgs_dxil_entry *e = pgs_dxil_bank_entries();
	D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
	D3D12_ROOT_SIGNATURE_DESC1 root;
	D3D12_ROOT_PARAMETER1 params[2];
	unsigned i;
	memset(params, 0, sizeof(params));
	params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	params[0].Constants.RegisterSpace = PGS12_PUSH_SPACE;
	params[0].Constants.Num32BitValues = 4;
	params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	params[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
	memset(&root, 0, sizeof(root));
	root.NumParameters = 2;
	root.pParameters = params;
	d->ops_root = pgs12_root_signature(d, &root, NULL);
	for (i = 0; i < PGS_DXIL_BANK_ENTRIES && e[i].module != PGS_DXIL_BUFFER_OPS; i++)
		;
	if (!d->ops_root || i == PGS_DXIL_BANK_ENTRIES)
		return 0;
	memset(&desc, 0, sizeof(desc));
	desc.pRootSignature = d->ops_root;
	desc.CS.pShaderBytecode = d->bank + e[i].offset;
	desc.CS.BytecodeLength = e[i].size;
	return SUCCEEDED(ID3D12Device_CreateComputePipelineState(d->dev, &desc, &pgs12_iid_pipeline_state,
		(void **)&d->ops_pipeline));
}

void pgs12_close(void)
{
	pgs12_device *d = pgs12_dev;
	if (!d)
		return;
	pgs12_release(d->ops_pipeline);
	pgs12_release(d->ops_root);
	pgs12_release(d->dispatch_signature);
	pgs12_release(d->sampler_heap);
	pgs12_release(d->targets);
	pgs12_release(d->heap);
	pgs12_release(d->fence);
	pgs12_release(d->adapter);
	pgs12_release(d->queue);
	pgs12_release(d->dev);
	free(d->bank);
	free(d);
	pgs12_dev = NULL;
}

int pgs12_open(struct ID3D12Device *device, struct ID3D12CommandQueue *queue)
{
	pgs12_device *d;
	D3D12_INDIRECT_ARGUMENT_DESC argument;
	D3D12_COMMAND_SIGNATURE_DESC signature;
	const uint8_t *frame;
	size_t frame_size, wrote = 0;
	unsigned i;

	pgs12_close();
	d = (pgs12_device *)calloc(1, sizeof(*d));
	if (!d)
		return 0;
	pgs12_dev = d;
	for (i = 0; i < 4; i++)
		retro_atomic_int_init(&d->counts[i], 0);
	d->dev = (ID3D12Device *)device;
	d->queue = (ID3D12CommandQueue *)queue;
	ID3D12Device_AddRef(d->dev);
	ID3D12CommandQueue_AddRef(d->queue);
	d->present_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	if (!pgs12_device_features(d))
		goto refused;
	pgs12_device_adapter(d);
	pgs12_device_limits(d);

	frame = pgs_dxil_bank_frame(&frame_size);
	d->bank = (uint8_t *)malloc(PGS_DXIL_BANK_RAW_SIZE);
	if (!d->bank || rzstd_decode(d->bank, PGS_DXIL_BANK_RAW_SIZE, frame, frame_size, &wrote) != RZSTD_PROCESS_END)
	{
		pgs_log(3, "D3D12: the shader bank does not decode.\n");
		goto refused;
	}

	memset(&argument, 0, sizeof(argument));
	argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
	memset(&signature, 0, sizeof(signature));
	signature.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
	signature.NumArgumentDescs = 1;
	signature.pArgumentDescs = &argument;
	if (FAILED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE, &pgs12_iid_fence, (void **)&d->fence)) ||
		FAILED(ID3D12Device_CreateCommandSignature(d->dev, &signature, NULL, &pgs12_iid_signature,
			(void **)&d->dispatch_signature)) ||
		!pgs12_descriptor_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, PGS12_HEAP_DESCRIPTORS, &d->heap,
			&d->heap_cpu, &d->heap_gpu, &d->heap_step) ||
		!pgs12_descriptor_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, PGS12_SAMPLER_DESCRIPTORS, &d->sampler_heap,
			&d->sampler_cpu, &d->sampler_gpu, &d->sampler_step) ||
		!pgs12_descriptor_heap(d, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, PGS12_TARGET_VIEWS, &d->targets, &d->targets_cpu,
			NULL, &d->targets_step) ||
		!pgs12_device_ops(d))
	{
		pgs_log(3, "D3D12: the device refused what paraLLEl-GS starts with.\n");
		goto refused;
	}
	pgs_log(1, "D3D12: %s, waves of %u to %u lanes, %s16-bit operations, %s, root signatures 1.%d.\n",
	        d->props.deviceName,
	        (unsigned)d->wave_min, (unsigned)d->wave_max, d->native_16bit ? "" : "no ",
	        d->uma ? "one memory" : d->upload_heap ? "GPU upload heaps" : "no GPU upload heaps",
	        d->serialize_root ? 1 : 0);
	return 1;

refused:
	pgs12_close();
	return 0;
}

/* --- the functions by name ------------------------------------------------------------------ */

typedef struct pgs12_function
{
	const char *name;
	PFN_vkVoidFunction function;
} pgs12_function;

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pgs12_GetDeviceProcAddr(VkDevice device, const char *name);

static const pgs12_function pgs12_functions[] = {
#define PGS12_FUNCTION(name) { "vk" #name, (PFN_vkVoidFunction)pgs12_##name }
	PGS12_FUNCTION(AllocateCommandBuffers),
	PGS12_FUNCTION(AllocateDescriptorSets),
	PGS12_FUNCTION(AllocateMemory),
	PGS12_FUNCTION(BeginCommandBuffer),
	PGS12_FUNCTION(BindBufferMemory),
	PGS12_FUNCTION(BindImageMemory),
	PGS12_FUNCTION(CmdBeginRenderPass),
	PGS12_FUNCTION(CmdBindDescriptorSets),
	PGS12_FUNCTION(CmdBindPipeline),
	PGS12_FUNCTION(CmdCopyBuffer),
	PGS12_FUNCTION(CmdCopyBufferToImage),
	PGS12_FUNCTION(CmdCopyImage),
	PGS12_FUNCTION(CmdDispatch),
	PGS12_FUNCTION(CmdDispatchIndirect),
	PGS12_FUNCTION(CmdDraw),
	PGS12_FUNCTION(CmdEndRenderPass),
	PGS12_FUNCTION(CmdFillBuffer),
	PGS12_FUNCTION(CmdPipelineBarrier2),
	PGS12_FUNCTION(CmdPushConstants),
	PGS12_FUNCTION(CmdSetBlendConstants),
	PGS12_FUNCTION(CmdSetScissor),
	PGS12_FUNCTION(CmdSetViewport),
	PGS12_FUNCTION(CreateBuffer),
	PGS12_FUNCTION(CreateBufferView),
	PGS12_FUNCTION(CreateCommandPool),
	PGS12_FUNCTION(CreateComputePipelines),
	PGS12_FUNCTION(CreateDescriptorPool),
	PGS12_FUNCTION(CreateDescriptorSetLayout),
	PGS12_FUNCTION(CreateDescriptorUpdateTemplate),
	PGS12_FUNCTION(CreateDevice),
	PGS12_FUNCTION(CreateFence),
	PGS12_FUNCTION(CreateFramebuffer),
	PGS12_FUNCTION(CreateGraphicsPipelines),
	PGS12_FUNCTION(CreateImage),
	PGS12_FUNCTION(CreateImageView),
	PGS12_FUNCTION(CreateInstance),
	PGS12_FUNCTION(CreatePipelineCache),
	PGS12_FUNCTION(CreatePipelineLayout),
	PGS12_FUNCTION(CreateRenderPass2),
	PGS12_FUNCTION(CreateSampler),
	PGS12_FUNCTION(CreateSemaphore),
	PGS12_FUNCTION(CreateShaderModule),
	PGS12_FUNCTION(DestroyBuffer),
	PGS12_FUNCTION(DestroyBufferView),
	PGS12_FUNCTION(DestroyCommandPool),
	PGS12_FUNCTION(DestroyDescriptorPool),
	PGS12_FUNCTION(DestroyDescriptorSetLayout),
	PGS12_FUNCTION(DestroyDescriptorUpdateTemplate),
	PGS12_FUNCTION(DestroyDevice),
	PGS12_FUNCTION(DestroyFence),
	PGS12_FUNCTION(DestroyFramebuffer),
	PGS12_FUNCTION(DestroyImage),
	PGS12_FUNCTION(DestroyImageView),
	PGS12_FUNCTION(DestroyInstance),
	PGS12_FUNCTION(DestroyPipeline),
	PGS12_FUNCTION(DestroyPipelineCache),
	PGS12_FUNCTION(DestroyPipelineLayout),
	PGS12_FUNCTION(DestroyRenderPass),
	PGS12_FUNCTION(DestroySampler),
	PGS12_FUNCTION(DestroySemaphore),
	PGS12_FUNCTION(DestroyShaderModule),
	PGS12_FUNCTION(DeviceWaitIdle),
	PGS12_FUNCTION(EndCommandBuffer),
	PGS12_FUNCTION(EnumerateDeviceExtensionProperties),
	PGS12_FUNCTION(EnumerateDeviceLayerProperties),
	PGS12_FUNCTION(EnumerateInstanceExtensionProperties),
	PGS12_FUNCTION(EnumerateInstanceLayerProperties),
	PGS12_FUNCTION(EnumerateInstanceVersion),
	PGS12_FUNCTION(EnumeratePhysicalDevices),
	{ "vkFlushMappedMemoryRanges", (PFN_vkVoidFunction)pgs12_MappedMemoryRanges },
	PGS12_FUNCTION(FreeCommandBuffers),
	PGS12_FUNCTION(FreeMemory),
	PGS12_FUNCTION(GetBufferMemoryRequirements2),
	PGS12_FUNCTION(GetDeviceProcAddr),
	PGS12_FUNCTION(GetDeviceQueue),
	PGS12_FUNCTION(GetImageMemoryRequirements),
	PGS12_FUNCTION(GetImageMemoryRequirements2),
	PGS12_FUNCTION(GetPhysicalDeviceFeatures),
	PGS12_FUNCTION(GetPhysicalDeviceFeatures2),
	PGS12_FUNCTION(GetPhysicalDeviceFormatProperties),
	PGS12_FUNCTION(GetPhysicalDeviceFormatProperties2),
	PGS12_FUNCTION(GetPhysicalDeviceImageFormatProperties),
	PGS12_FUNCTION(GetPhysicalDeviceMemoryProperties),
	PGS12_FUNCTION(GetPhysicalDeviceMemoryProperties2),
	PGS12_FUNCTION(GetPhysicalDeviceProperties),
	PGS12_FUNCTION(GetPhysicalDeviceProperties2),
	PGS12_FUNCTION(GetPhysicalDeviceQueueFamilyProperties),
	PGS12_FUNCTION(GetPhysicalDeviceQueueFamilyProperties2),
	PGS12_FUNCTION(GetPhysicalDeviceSparseImageFormatProperties),
	PGS12_FUNCTION(GetPipelineCacheData),
	PGS12_FUNCTION(GetSemaphoreCounterValue),
	{ "vkInvalidateMappedMemoryRanges", (PFN_vkVoidFunction)pgs12_MappedMemoryRanges },
	PGS12_FUNCTION(MapMemory),
	PGS12_FUNCTION(QueueSubmit2),
	PGS12_FUNCTION(ResetCommandPool),
	PGS12_FUNCTION(ResetDescriptorPool),
	PGS12_FUNCTION(ResetFences),
	PGS12_FUNCTION(TrimCommandPool),
	PGS12_FUNCTION(UnmapMemory),
	PGS12_FUNCTION(UpdateDescriptorSetWithTemplate),
	PGS12_FUNCTION(UpdateDescriptorSets),
	PGS12_FUNCTION(WaitForFences),
	PGS12_FUNCTION(WaitSemaphores)
#undef PGS12_FUNCTION
};

PFN_vkVoidFunction VKAPI_CALL pgs12_get_instance_proc_addr(VkInstance instance, const char *name)
{
	size_t length = strlen(name);
	unsigned i;
	(void)instance;
	if (!strcmp(name, "vkGetInstanceProcAddr"))
		return (PFN_vkVoidFunction)pgs12_get_instance_proc_addr;
	/* (an extension's function goes by the core one's name) */
	if (length > 3 && !strcmp(name + length - 3, "KHR"))
		length -= 3;
	for (i = 0; i < sizeof(pgs12_functions) / sizeof(pgs12_functions[0]); i++)
		if (!strncmp(pgs12_functions[i].name, name, length) && !pgs12_functions[i].name[length])
			return pgs12_functions[i].function;
	return NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pgs12_GetDeviceProcAddr(VkDevice device, const char *name)
{
	(void)device;
	return pgs12_get_instance_proc_addr(VK_NULL_HANDLE, name);
}

#else
/* (not a unit with nothing in it) */
typedef int pgs12_not_here;
#endif
