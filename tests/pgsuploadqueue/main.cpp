// pgs_upload_queue.c against GSRenderer's texture upload queue it
// replaces (Old below, from git: create_cached_texture's barriers and
// push, the CPU scratch and indirection set on the latest upload,
// flush_cache_upload): random runs of uploads queued, some given a
// scratch copy or an indirection (more than once, too), and flushes.
// pgs_dispatch_upload_texture is this test's (it logs the upload it is
// given); the barriers recorded, the regions, every upload as it is
// recorded, every reference count after each step and every image and
// buffer let go exactly once at the end must match. The old queue's
// handles are counted references as Granite's IntrusivePtr is.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "pgs_upload_queue.h"
#include "cmdbuf.h"
#include "buffer_create.h"
#include "image_make.h"

using namespace ParallelGS;

enum { MAX_OBJECTS = 256 };
struct Side
{
	granite_image_handle images[MAX_OBJECTS];
	granite_buffer_handle buffers[MAX_OBJECTS];
	int images_gone[MAX_OBJECTS], buffers_gone[MAX_OBJECTS];
	std::vector<uint64_t> log;
};
static Side sides[2];
static Side *cur;
static granite_handle_owner owners[2];

static void put(uint64_t v) { cur->log.push_back(v); }
static void retire_buffer(void *d, granite_buffer_handle *h)
{
	Side *s = static_cast<Side *>(d);
	s->buffers_gone[h - s->buffers]++;
}
static void retire_image(void *d, granite_image_handle *h)
{
	Side *s = static_cast<Side *>(d);
	s->images_gone[h - s->images]++;
}

/* the command sink */
void granite_cmdbuf_barrier_dep(granite_cmdbuf *, const VkDependencyInfo *dep)
{
	put(1); put(dep->sType); put(dep->memoryBarrierCount); put(dep->bufferMemoryBarrierCount);
	put(dep->imageMemoryBarrierCount);
	for (uint32_t i = 0; i < dep->imageMemoryBarrierCount; i++)
	{
		const VkImageMemoryBarrier2 &b = dep->pImageMemoryBarriers[i];
		put(b.sType); put(uint64_t(uintptr_t(b.pNext))); put(b.srcStageMask); put(b.srcAccessMask);
		put(b.dstStageMask); put(b.dstAccessMask); put(b.oldLayout); put(b.newLayout);
		put(b.srcQueueFamilyIndex); put(b.dstQueueFamilyIndex); put(uint64_t(uintptr_t(b.image)));
		put(b.subresourceRange.aspectMask); put(b.subresourceRange.baseMipLevel);
		put(b.subresourceRange.levelCount); put(b.subresourceRange.baseArrayLayer);
		put(b.subresourceRange.layerCount);
	}
}
void granite_cmdbuf_begin_region(granite_cmdbuf *, const char *name, const float *)
{
	put(2);
	for (const char *p = name; *p; p++)
		put(uint64_t(*p));
}
void granite_cmdbuf_end_region(granite_cmdbuf *) { put(3); }
static int image_id(const granite_image_handle *h) { return h ? int(h - cur->images) : -1; }
static int buffer_id(const granite_buffer_handle *h) { return h ? int(h - cur->buffers) : -1; }
namespace ParallelGS
{
int pgs_dispatch_upload_texture(const pgs_dispatch_ctx *, granite_program *program, const pgs_texture_upload_source *u)
{
	put(4); put(uint64_t(uintptr_t(program))); put(uint64_t(image_id(u->image)));
	put(u->tex0); put(u->texa); put(u->clamp); put(u->miptbp1_3); put(u->miptbp4_6);
	put(u->rect_x); put(u->rect_y); put(u->base0); put(u->palette_bank); put(u->latest_palette_bank);
	put(u->samples); put(u->hash);
	put(uint64_t(buffer_id(u->scratch.buffer))); put(u->scratch.offset); put(u->scratch.size);
	put(uint64_t(buffer_id(u->indirection.buffer))); put(u->indirection.offset); put(u->indirection.size);
	put(uint64_t(buffer_id(u->indirect))); put(u->indirect_offset);
	return 1;
}
}

/* the old queue */
namespace Old
{
template <typename T, void (*Retain)(T *), void (*Release)(T *)>
struct Handle
{
	T *p = nullptr;
	Handle() = default;
	explicit Handle(T *q, bool retain) : p(q) { if (p && retain) Retain(p); }
	Handle(const Handle &o) : p(o.p) { if (p) Retain(p); }
	Handle &operator=(const Handle &o) { if (o.p) Retain(o.p); reset(); p = o.p; return *this; }
	~Handle() { reset(); }
	void reset() { if (p) Release(p); p = nullptr; }
	T *get() const { return p; }
	T *operator->() const { return p; }
	explicit operator bool() const { return p != nullptr; }
};
static void ir(granite_image_handle *h) { granite_image_retain(h); }
static void irel(granite_image_handle *h) { granite_image_release(h); }
static void br(granite_buffer_handle *h) { granite_buffer_retain(h); }
static void brel(granite_buffer_handle *h) { granite_buffer_release(h); }
typedef Handle<granite_image_handle, ir, irel> ImageHandle;
typedef Handle<granite_buffer_handle, br, brel> BufferHandle;

struct TextureUpload
{
	ImageHandle image;
	pgs_texture_upload_source desc; /* (the registers as the old TextureDescriptor carried them) */
	struct { BufferHandle buffer; VkDeviceSize offset = 0, size = 0; } scratch;
	struct
	{
		BufferHandle buffer;
		VkDeviceSize offset = 0;
		VkDeviceSize size = 0;
		BufferHandle indirect;
		VkDeviceSize indirect_offset = 0;
	} indirection;
};

struct Queue
{
	std::vector<TextureUpload> texture_uploads;
	std::vector<VkImageMemoryBarrier2> pre_image_barriers, post_image_barriers;
	granite_program *upload_programs[2];

	void push(const ImageHandle &img, const pgs_texture_upload_source &desc)
	{
		VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
		barrier.image = img->state.image;
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };

		pre_image_barriers.push_back(barrier);

		barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

		post_image_barriers.push_back(barrier);
		TextureUpload u;
		u.image = img;
		u.desc = desc;
		texture_uploads.push_back(u);
	}

	void flush(granite_cmdbuf *c)
	{
		if (texture_uploads.empty())
			return;
		VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
		dep.imageMemoryBarrierCount = pre_image_barriers.size();
		dep.pImageMemoryBarriers = pre_image_barriers.data();
		granite_cmdbuf_barrier_dep(c, &dep);

		granite_cmdbuf_begin_region(c, "cache-upload", nullptr);
		for (TextureUpload &upload : texture_uploads)
		{
			pgs_texture_upload_source source = upload.desc;
			source.image = upload.image.get();
			source.scratch = { upload.scratch.buffer.get(), upload.scratch.offset, upload.scratch.size };
			source.indirection = { upload.indirection.buffer.get(), upload.indirection.offset, upload.indirection.size };
			source.indirect = upload.indirection.indirect.get();
			source.indirect_offset = upload.indirection.indirect_offset;
			pgs_dispatch_upload_texture(nullptr, upload_programs[int(source.samples > 1)], &source);
		}
		granite_cmdbuf_end_region(c);

		dep.imageMemoryBarrierCount = post_image_barriers.size();
		dep.pImageMemoryBarriers = post_image_barriers.data();
		granite_cmdbuf_barrier_dep(c, &dep);

		texture_uploads.clear();
		pre_image_barriers.clear();
		post_image_barriers.clear();
	}
};
}

static uint64_t rng = 0x5851f42d4c957f2dull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static void reset_side(Side &s, int which)
{
	for (int i = 0; i < MAX_OBJECTS; i++)
	{
		memset(static_cast<void *>(&s.images[i]), 0, sizeof(s.images[i]));
		s.images[i].refs = 1;
		s.images[i].owner = &owners[which];
		s.images[i].state.image = (VkImage)(uintptr_t)(0x1000 + i);
		memset(static_cast<void *>(&s.buffers[i]), 0, sizeof(s.buffers[i]));
		s.buffers[i].refs = 1;
		s.buffers[i].owner = &owners[which];
	}
	memset(s.images_gone, 0, sizeof(s.images_gone));
	memset(s.buffers_gone, 0, sizeof(s.buffers_gone));
	s.log.clear();
}

static void dump_refs()
{
	for (int i = 0; i < MAX_OBJECTS; i++)
	{
		put(uint64_t(cur->images[i].refs));
		put(uint64_t(cur->buffers[i].refs));
	}
}

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 3000;
	unsigned pushed = 0, flushed = 0, scratches = 0, indirections = 0;
	owners[0].device = &sides[0];
	owners[1].device = &sides[1];
	owners[0].retire_buffer = owners[1].retire_buffer = retire_buffer;
	owners[0].retire_image = owners[1].retire_image = retire_image;
	static granite_program programs[2];

	for (int run = 0; run < runs && !fails; run++)
	{
		const uint64_t seed = rng;
		const int steps = 1 + int(rnd(120));
		const uint32_t capacity = 1 + uint32_t(rnd(8));
		uint64_t after = 0;
		for (int side = 0; side < 2; side++)
		{
			cur = &sides[side];
			reset_side(*cur, side);
			rng = seed;
			granite_cmdbuf c;
			memset(&c, 0, sizeof(c));
			Old::Queue old;
			old.upload_programs[0] = &programs[0];
			old.upload_programs[1] = &programs[1];
			pgs_upload_queue q;
			if (side)
				CHECK(pgs_upload_queue_init(&q, capacity), "run %d: no queue", run);
			bool any = false;
			for (int step = 0; step < steps; step++)
			{
				const unsigned op = unsigned(rnd(6));
				if (op <= 2)
				{
					granite_image_handle *img = &cur->images[rnd(MAX_OBJECTS)];
					pgs_texture_upload_source d;
					memset(&d, 0, sizeof(d));
					d.tex0 = (uint64_t(rnd(1u << 31)) << 32) | rnd(1u << 31);
					d.texa = rnd(1u << 30);
					d.clamp = rnd(1u << 30);
					d.miptbp1_3 = rnd(1u << 30);
					d.miptbp4_6 = rnd(1u << 30);
					d.rect_x = uint32_t(rnd(2048));
					d.rect_y = uint32_t(rnd(2048));
					d.rect_width = 1 + uint32_t(rnd(1024));
					d.rect_height = 1 + uint32_t(rnd(1024));
					d.base0 = uint32_t(rnd(16384));
					d.palette_bank = uint32_t(rnd(1024));
					d.latest_palette_bank = uint32_t(rnd(1024));
					d.samples = rnd(2) ? 1u : 1u << rnd(4);
					d.hash = rnd(1ull << 62);
					if (!side)
					{
						/* (the image as the renderer holds it: its own reference) */
						Old::ImageHandle h(img, true);
						old.push(h, d);
					}
					else
					{
						pgs_texture_upload_source *u = pgs_upload_queue_push(&q, img);
						const granite_image_handle *keep = u->image;
						*u = d;
						u->image = keep;
					}
					any = true;
					pushed += side;
				}
				else if (op == 3 && any)
				{
					granite_buffer_handle *b = &cur->buffers[rnd(MAX_OBJECTS)];
					const VkDeviceSize o = rnd(1 << 20), n = rnd(1 << 16);
					if (!side)
					{
						Old::TextureUpload &u = old.texture_uploads.back();
						u.scratch.offset = o;
						u.scratch.size = n;
						u.scratch.buffer = Old::BufferHandle(b, true);
					}
					else
						pgs_upload_set_scratch(pgs_upload_queue_back(&q), b, o, n);
					scratches += side;
				}
				else if (op == 4 && any)
				{
					granite_buffer_handle *b = &cur->buffers[rnd(MAX_OBJECTS)];
					granite_buffer_handle *ind = rnd(3) ? b : &cur->buffers[rnd(MAX_OBJECTS)];
					const VkDeviceSize o = rnd(1 << 20), n = rnd(1 << 16), io = rnd(1 << 20);
					if (!side)
					{
						Old::TextureUpload &u = old.texture_uploads.back();
						u.indirection.indirect = Old::BufferHandle(ind, true);
						u.indirection.indirect_offset = io;
						u.indirection.buffer = Old::BufferHandle(b, true);
						u.indirection.offset = o;
						u.indirection.size = n;
					}
					else
						pgs_upload_set_indirection(pgs_upload_queue_back(&q), b, o, n, ind, io);
					indirections += side;
				}
				else if (op == 5)
				{
					if (!side)
						old.flush(&c);
					else
					{
						pgs_dispatch_ctx ctx;
						memset(&ctx, 0, sizeof(ctx));
						ctx.cmd = &c;
						{ granite_program *const pp[2] = { &programs[0], &programs[1] }; pgs_upload_queue_flush(&q, &ctx, pp); }
					}
					any = false;
					flushed += side;
				}
				dump_refs();
			}
			/* (teardown: what is still queued let go) */
			if (side)
				pgs_upload_queue_free(&q);
			else
				old = Old::Queue();
			dump_refs();
			/* the objects' own references */
			for (int i = 0; i < MAX_OBJECTS; i++)
			{
				granite_image_release(&cur->images[i]);
				granite_buffer_release(&cur->buffers[i]);
			}
			if (!side)
				after = rng;
			else
				CHECK(rng == after, "run %d: the two drew differently", run);
		}
		const Side &a = sides[0], &b = sides[1];
		size_t at = 0;
		while (at < a.log.size() && at < b.log.size() && a.log[at] == b.log[at])
			at++;
		CHECK(a.log.size() == b.log.size() && at == a.log.size(), "run %d: the logs differ at %zu (%zu against %zu)",
		      run, at, a.log.size(), b.log.size());
		for (int i = 0; i < MAX_OBJECTS; i++)
		{
			CHECK(b.images_gone[i] == 1 && b.buffers_gone[i] == 1, "run %d: object %d let go %d / %d times", run, i,
			      b.images_gone[i], b.buffers_gone[i]);
			CHECK(a.images_gone[i] == 1 && a.buffers_gone[i] == 1, "run %d: old object %d let go %d / %d times", run, i,
			      a.images_gone[i], a.buffers_gone[i]);
		}
	}
	if (fails)
	{
		printf("pgsuploadqueue: FAILED\n");
		return 1;
	}
	printf("pgsuploadqueue: %d runs as before (%u uploads queued, %u CPU scratch copies, %u indirections, %u flushes), "
	       "every image and buffer let go once\n", runs, pushed, scratches, indirections, flushed);
	return 0;
}
