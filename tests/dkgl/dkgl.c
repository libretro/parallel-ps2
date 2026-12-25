/* deko3d on a desktop OpenGL: enough of it to run the core's deko3d
 * renderer where there is no console, and to hold it to what a console
 * would not forgive.
 *
 * Commands are kept as they are recorded and carried out when their list
 * is submitted, in order, each program by the GLSL its DKSH was compiled
 * from (tools/deko3d/dk_glsl.h). So the picture says whether the renderer
 * asks for the right things. That the hardware's own programs draw the
 * same is for the compiler and a console to say.
 *
 * What it checks, counting each into dkgl_failures:
 *  - ordering: an image read that was written since the last barrier, or
 *    written that was read; after a copy, only a full barrier will do.
 *    (Copies are in order among themselves: deko3d launches each with
 *    NON_PIPELINED, the copy engine idle before it. Not a blit, the 2D
 *    engine's.);
 *  - lifetimes: a submission is not finished until it is waited for or
 *    some later ones are in, and until then what it read of the CPU's
 *    must not change (held to a hash), its command memory must not be
 *    given out again, and no image may be made over one it uses. What it
 *    writes for the CPU is not there before it has finished;
 *  - the frontend's image: given with a fence signalled and flushed, and
 *    neither written nor its memory reused until its sync index is waited
 *    for;
 *  - what deko3d's own debug library checks: alignments, bounds, flags,
 *    formats; and memory blocks made while the core is playing. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glad.h"

#include "dkgl.h"
#include "../../tools/deko3d/dk_glsl.h"
#include "GS/Renderers/Deko3D/GSDekoBank.h"

unsigned dkgl_failures;
unsigned dkgl_draws, dkgl_submissions, dkgl_barriers, dkgl_full_barriers, dkgl_waits;
unsigned char dkgl_program_used[1024];
int dkgl_playing;

#define FAIL(...) do { if (dkgl_failures++ < 40) { printf("dkgl: FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(c, ...) do { if (!(c)) FAIL(__VA_ARGS__); } while (0)

/* Submissions the GPU stays behind by, unless waited for */
#define LAG 2

/* --- memory --------------------------------------------------------------- */

struct tag_DkMemBlock
{
	uint8_t* cpu;
	uint32_t size, flags;
};
static struct { int dummy; } s_device;
static int s_blocks;

/* GPU addresses are the memory's own, so a command's data is where it
 * says. The registry finds the block of one. */
#define MAX_BLOCKS 256
static DkMemBlock s_block[MAX_BLOCKS];

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const* m)
{
	DkMemBlock b = (DkMemBlock)calloc(1, sizeof(*b));
	int i;
	CHECK(!dkgl_playing, "a memory block of %u bytes made while the core plays", m->size);
	CHECK(m->size && !(m->size % DK_MEMBLOCK_ALIGNMENT), "a memory block of %u bytes", m->size);
	CHECK(m->storage && !((uintptr_t)m->storage % DK_MEMBLOCK_ALIGNMENT),
		"a memory block with no storage of the core's: deko3d ends the process when it has none");
	b->cpu   = (uint8_t*)m->storage;
	b->size  = m->size;
	b->flags = m->flags;
	for (i = 0; i < MAX_BLOCKS && s_block[i]; i++) ;
	if (i == MAX_BLOCKS)
		abort();
	s_block[i] = b;
	s_blocks++;
	return b;
}

void* dkMemBlockGetCpuAddr(DkMemBlock b) { return b->cpu; }
DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock b) { return (DkGpuAddr)(uintptr_t)b->cpu; }
uint32_t dkMemBlockGetSize(DkMemBlock b) { return b->size; }
DkResult dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t o, uint32_t n) { (void)b; (void)o; (void)n; return DkResult_Success; }

static int in_a_block(DkGpuAddr a, uint32_t size)
{
	int i;
	for (i = 0; i < MAX_BLOCKS; i++)
		if (s_block[i] && a >= (DkGpuAddr)(uintptr_t)s_block[i]->cpu
			&& a + size <= (DkGpuAddr)(uintptr_t)s_block[i]->cpu + s_block[i]->size)
			return 1;
	return 0;
}

/* --- submissions ---------------------------------------------------------- */

static uint64_t s_signalled = 0; /* the last fence signalled */
static uint64_t s_flushed   = 0; /* ...and handed to the GPU */
static uint64_t s_completed = 0;

/* Memory a submission read, unchanged until it is finished; and what it
 * writes into the CPU's then */
typedef struct held { uint64_t serial; const uint8_t* at; uint32_t size; uint64_t hash; const char* what; } held_t;
typedef struct written { uint64_t serial; uint8_t* at; uint32_t row, rows, pitch; uint8_t* data; } written_t;
typedef struct slice { uint64_t serial; DkGpuAddr at; uint32_t size; } slice_t;
static held_t* s_held;
static size_t s_held_n, s_held_cap;
static written_t* s_written;
static size_t s_written_n, s_written_cap;
static slice_t s_slices[4096];
static unsigned s_slice_n;

static uint64_t hash_of(const uint8_t* p, uint32_t n)
{
	uint64_t h = 1469598103934665603ULL;
	for (; n >= 8; n -= 8, p += 8)
	{
		uint64_t v;
		memcpy(&v, p, 8);
		h = (h ^ v) * 1099511628211ULL;
		h ^= h >> 29;
	}
	while (n--)
		h = (h ^ *p++) * 1099511628211ULL;
	return h;
}

static void hold(DkGpuAddr at, uint32_t size, const char* what)
{
	held_t* h;
	if (!size)
		return;
	if (s_held_n == s_held_cap)
		s_held = (held_t*)realloc(s_held, (s_held_cap = s_held_cap ? s_held_cap * 2 : 4096) * sizeof(*s_held));
	h         = &s_held[s_held_n++];
	h->serial = s_signalled + 1;
	h->at     = (const uint8_t*)(uintptr_t)at;
	h->size   = size;
	h->hash   = hash_of(h->at, size);
	h->what   = what;
}

static void complete(uint64_t serial)
{
	size_t i, n;
	if (serial <= s_completed)
		return;
	for (i = n = 0; i < s_held_n; i++)
	{
		held_t* h = &s_held[i];
		if (h->serial > serial)
		{
			s_held[n++] = *h;
			continue;
		}
		CHECK(hash_of(h->at, h->size) == h->hash, "%s changed before submission %llu, which reads them, had finished",
			h->what, (unsigned long long)h->serial);
	}
	s_held_n = n;
	for (i = n = 0; i < s_written_n; i++)
	{
		written_t* w = &s_written[i];
		uint32_t y;
		if (w->serial > serial)
		{
			s_written[n++] = *w;
			continue;
		}
		for (y = 0; y < w->rows; y++)
			memcpy(w->at + (size_t)y * w->pitch, w->data + (size_t)y * w->row, w->row);
		free(w->data);
	}
	s_written_n = n;
	for (i = n = 0; i < s_slice_n; i++)
		if (s_slices[i].serial > serial)
			s_slices[n++] = s_slices[i];
	s_slice_n   = (unsigned)n;
	s_completed = serial;
}

typedef struct fence { uint64_t serial; uint32_t valid; uint32_t flush; } fence_t;

DkResult dkFenceWait(DkFence* f, int64_t timeout)
{
	const fence_t* x = (const fence_t*)f;
	if (!x->valid)
		return DkResult_Success;
	CHECK(x->serial <= s_flushed, "a fence is waited for that the queue was not flushed after");
	if (x->serial + LAG <= s_signalled)
		complete(x->serial);
	if (x->serial <= s_completed)
		return DkResult_Success;
	if (timeout == 0)
		return DkResult_Timeout;
	dkgl_waits++;
	complete(x->serial);
	return DkResult_Success;
}

/* --- images --------------------------------------------------------------- */

typedef struct format { GLenum internal, format, type; unsigned bytes, block; unsigned flags; } format_t;

static const format_t* format_of(DkImageFormat f)
{
	static const format_t rgba8  = {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 0};
	static const format_t rgba16 = {GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT, 8, 1, 0};
	static const format_t depth  = {GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, 1,
		DkImageFormatFlags_IsDepth};
	static const format_t r8     = {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 1, 0};
	static const format_t r16ui  = {GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT, 2, 1, DkImageFormatFlags_IsInt};
	static const format_t r32ui  = {GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, 4, 1, DkImageFormatFlags_IsInt};
	static const format_t r32f   = {GL_R32F, GL_RED, GL_FLOAT, 4, 1, 0};
	static const format_t bc1    = {GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, 8, 4, 0};
	static const format_t bc2    = {GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 16, 4, 0};
	static const format_t bc3    = {GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 16, 4, 0};
	static const format_t bc7    = {GL_COMPRESSED_RGBA_BPTC_UNORM_ARB, 0, 0, 16, 4, 0};
	switch (f)
	{
		case DkImageFormat_RGBA8_Unorm:    return &rgba8;
		case DkImageFormat_RGBA16_Unorm:   return &rgba16;
		case DkImageFormat_ZF32_X24S8:     return &depth;
		case DkImageFormat_R8_Unorm:       return &r8;
		case DkImageFormat_R16_Uint:       return &r16ui;
		case DkImageFormat_R32_Uint:       return &r32ui;
		case DkImageFormat_R32_Float:      return &r32f;
		case DkImageFormat_RGBA_BC1:       return &bc1;
		case DkImageFormat_RGBA_BC2:       return &bc2;
		case DkImageFormat_RGBA_BC3:       return &bc3;
		case DkImageFormat_RGBA_BC7_Unorm: return &bc7;
		default: break;
	}
	FAIL("image format %d", (int)f);
	return &rgba8;
}

/* What is behind a DkImage: its texture, where it lies, who has it */
typedef struct image
{
	GLuint tex;
	uint32_t w, h, levels, flags;
	DkImageFormat format;
	DkGpuAddr at;
	uint64_t size;
	uint64_t used;      /* the last submission that has it */
	int frontend;       /* the sync index it is shown under, or -1 */
	/* By what, since the last barrier that settles it: a draw's writes and
	 * reads, for other draws (1, 1) and for the copy engine (2, 4), which
	 * a barrier for fragments does not have wait; a copy's reads (2) */
	uint8_t drawn, copied, sampled;
} image_t;

#define MAX_IMAGES 65536
static image_t* s_images[MAX_IMAGES];
static uint32_t s_image_n = 1;
static uint32_t s_live_first = 1;

typedef struct dk_image { uint32_t id, w, h, levels, flags; DkImageFormat format; uint64_t size; } dk_image_t;
typedef struct dk_descriptor { uint32_t magic, id; uint8_t swizzle[4]; } dk_descriptor_t;
typedef struct dk_sampler { uint32_t magic, id; } dk_sampler_t;
#define DESCRIPTOR_MAGIC 0x44455343u
#define SAMPLER_MAGIC    0x53414D50u

uint32_t dkImageFormatGetFlags(DkImageFormat f) { return format_of(f)->flags; }

void dkImageLayoutInitialize(DkImageLayout* o, DkImageLayoutMaker const* m)
{
	dk_image_t* l     = (dk_image_t*)o;
	const format_t* f = format_of(m->format);
	uint32_t i;
	memset(o, 0, sizeof(*o));
	CHECK(m->type == DkImageType_2D && m->dimensions[0] && m->dimensions[1] && m->mipLevels, "an image layout of nothing");
	CHECK(m->dimensions[0] <= 16384 && m->dimensions[1] <= 16384, "an image of %ux%u", m->dimensions[0], m->dimensions[1]);
	l->w      = m->dimensions[0];
	l->h      = m->dimensions[1];
	l->levels = m->mipLevels;
	l->flags  = m->flags;
	l->format = m->format;
	/* rows and columns of whole blocks of 64 bytes by 128 rows, as block
	 * linear images near enough take */
	for (i = 0; i < l->levels; i++)
	{
		const uint64_t w = (((l->w >> i ? l->w >> i : 1) + f->block - 1) / f->block * f->bytes + 63) & ~63u;
		const uint64_t h = (((l->h >> i ? l->h >> i : 1) + f->block - 1) / f->block + 127) & ~127u;
		l->size += w * h;
	}
}
uint64_t dkImageLayoutGetSize(DkImageLayout const* o) { return ((const dk_image_t*)o)->size; }
/* (a depth buffer is of whole big pages: dk_image.cpp) */
uint32_t dkImageLayoutGetAlignment(DkImageLayout const* o)
{
	return (format_of(((const dk_image_t*)o)->format)->flags & DkImageFormatFlags_IsDepth) ? 0x10000 : 512;
}

void dkImageInitialize(DkImage* o, DkImageLayout const* layout, DkMemBlock block, uint32_t offset)
{
	dk_image_t* l     = (dk_image_t*)o;
	const format_t* f;
	image_t* im;
	uint32_t i;
	memcpy(o, layout, sizeof(*o));
	f = format_of(l->format);
	CHECK(!(offset % dkImageLayoutGetAlignment(layout)), "an image at %u", offset);
	CHECK(offset + l->size <= block->size, "an image past its memory block");
	CHECK(block->flags & DkMemBlockFlags_Image, "an image in a memory block for none");
	im = (image_t*)calloc(1, sizeof(*im));
	im->w        = l->w;
	im->h        = l->h;
	im->levels   = l->levels;
	im->flags    = l->flags;
	im->format   = l->format;
	im->at       = (DkGpuAddr)(uintptr_t)block->cpu + offset;
	im->size     = l->size;
	im->frontend = -1;
	/* What it lies over is gone: the GPU must be done with it */
	for (i = s_live_first; i < s_image_n; i++)
	{
		image_t* old = s_images[i];
		if (!old || old->at >= im->at + im->size || im->at >= old->at + old->size)
			continue;
		CHECK(old->used <= s_completed, "an image made over one submission %llu uses, which has not finished",
			(unsigned long long)old->used);
		CHECK(old->frontend < 0, "an image made over the frame the frontend has");
		glDeleteTextures(1, &old->tex);
		free(old);
		s_images[i] = NULL;
	}
	while (s_live_first < s_image_n && !s_images[s_live_first])
		s_live_first++;
	if (s_image_n == MAX_IMAGES)
	{
		printf("dkgl: too many images\n");
		exit(1);
	}
	glCreateTextures(GL_TEXTURE_2D, 1, &im->tex);
	glTextureStorage2D(im->tex, (GLsizei)im->levels, f->internal, (GLsizei)im->w, (GLsizei)im->h);
	/* (what the memory held: anything but what a test would take for right) */
	if (f->block == 1)
	{
		static const uint8_t junk[16] = {0xA5, 0x5A, 0xC3, 0x99, 0xA5, 0x5A, 0xC3, 0x99, 0xA5, 0x5A, 0xC3, 0x99, 0xA5, 0x5A, 0xC3, 0x99};
		const float junk_depth[2] = {0.77f, 0.0f};
		for (i = 0; i < im->levels; i++)
			glClearTexImage(im->tex, (GLint)i, f->format, f->type,
				(f->flags & DkImageFormatFlags_IsDepth) ? (const void*)junk_depth : (const void*)junk);
	}
	l->id               = s_image_n;
	s_images[s_image_n++] = im;
}

DkGpuAddr dkImageGetGpuAddr(DkImage const* o)
{
	const dk_image_t* l = (const dk_image_t*)o;
	return s_images[l->id] ? s_images[l->id]->at : DK_GPU_ADDR_INVALID;
}

static image_t* image_of(uint32_t id, const char* what)
{
	image_t* im = id < s_image_n ? s_images[id] : NULL;
	CHECK(im, "%s of an image that is gone", what);
	if (im)
		im->used = s_signalled + 1;
	return im;
}

void dkImageDescriptorInitialize(DkImageDescriptor* o, DkImageView const* v, bool store, bool decay)
{
	dk_descriptor_t* d = (dk_descriptor_t*)o;
	int i;
	(void)store;
	(void)decay;
	memset(o, 0, sizeof(*o));
	d->magic = DESCRIPTOR_MAGIC;
	d->id    = ((const dk_image_t*)v->pImage)->id;
	for (i = 0; i < 4; i++)
		d->swizzle[i] = (uint8_t)v->swizzle[i];
}

static struct { DkSampler s; GLuint gl; } s_sampler[4096];
static uint32_t s_sampler_n;

void dkSamplerDescriptorInitialize(DkSamplerDescriptor* o, DkSampler const* s)
{
	static const GLenum wrap[] = {GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_BORDER};
	dk_sampler_t* d = (dk_sampler_t*)o;
	const int ml    = s->minFilter == DkFilter_Linear;
	GLuint g;
	uint32_t i;
	memset(o, 0, sizeof(*o));
	d->magic = SAMPLER_MAGIC;
	for (i = 0; i < s_sampler_n; i++)
		if (!memcmp(&s_sampler[i].s, s, sizeof(*s)))
			break;
	d->id = i;
	if (i < s_sampler_n)
		return;
	if (i == 4096)
		abort();
	glCreateSamplers(1, &g);
	glSamplerParameteri(g, GL_TEXTURE_MAG_FILTER, s->magFilter == DkFilter_Linear ? GL_LINEAR : GL_NEAREST);
	glSamplerParameteri(g, GL_TEXTURE_MIN_FILTER,
		s->mipFilter == DkMipFilter_None      ? (ml ? GL_LINEAR : GL_NEAREST)
		: s->mipFilter == DkMipFilter_Nearest ? (ml ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST)
		                                      : (ml ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR));
	glSamplerParameteri(g, GL_TEXTURE_WRAP_S, (GLint)wrap[s->wrapMode[0]]);
	glSamplerParameteri(g, GL_TEXTURE_WRAP_T, (GLint)wrap[s->wrapMode[1]]);
	glSamplerParameterf(g, GL_TEXTURE_MIN_LOD, s->lodClampMin);
	glSamplerParameterf(g, GL_TEXTURE_MAX_LOD, s->lodClampMax);
	if (s->maxAnisotropy > 1.0f)
		glSamplerParameterf(g, GL_TEXTURE_MAX_ANISOTROPY_EXT, s->maxAnisotropy);
	s_sampler[i].s  = *s;
	s_sampler[i].gl = g;
	s_sampler_n++;
}

/* --- programs ------------------------------------------------------------- */

typedef struct dk_shader { uint32_t magic, program; } dk_shader_t;
#define SHADER_MAGIC 0x53484452u
static gs_dk_bank s_bank;
static GLuint s_shader[GS_DK_PROGRAMS];
/* what each pair links to, and the textures it reads */
static struct { GLuint gl; uint8_t reads[8]; } s_linked[GS_DK_VS_COUNT][GS_DK_PS_COUNT];

void dkShaderInitialize(DkShader* o, DkShaderMaker const* m)
{
	dk_shader_t* d = (dk_shader_t*)o;
	const uint32_t* c = (const uint32_t*)m->control;
	uint32_t i;
	memset(o, 0, sizeof(*o));
	CHECK(m->codeMem->flags & DkMemBlockFlags_Code, "a shader in a memory block for none");
	CHECK(!(m->codeOffset % DK_SHADER_CODE_ALIGNMENT), "a shader's code at %u", m->codeOffset);
	CHECK(c && c[0] == GS_DK_DKSH_MAGIC, "a shader that is no DKSH");
	CHECK(m->codeOffset + c[3] <= m->codeMem->size - DK_SHADER_CODE_UNUSABLE_SIZE, "a shader's code past its memory");
	/* which one it is, by what it says and its code */
	for (i = 0; i < GS_DK_PROGRAMS; i++)
	{
		const uint32_t* k = (const uint32_t*)gs_dk_bank_control(&s_bank, i);
		if (gs_dk_bank_code_offset(&s_bank, i) == m->codeOffset && !memcmp(k, c, k[2])
			&& !memcmp(s_bank.code + m->codeOffset, m->codeMem->cpu + m->codeOffset, k[3]))
			break;
	}
	CHECK(i < GS_DK_PROGRAMS, "a shader that is not of the bank");
	d->magic   = SHADER_MAGIC;
	d->program = i;
}
bool dkShaderIsValid(DkShader const* o) { return ((const dk_shader_t*)o)->magic == SHADER_MAGIC; }
DkStage dkShaderGetStage(DkShader const* o)
{
	return ((const dk_shader_t*)o)->program < GS_DK_VS_COUNT ? DkStage_Vertex : DkStage_Fragment;
}

static GLuint shader_of(uint32_t program)
{
	char log[2048];
	GLint ok = 0;
	char* src;
	if (s_shader[program])
		return s_shader[program];
	s_shader[program] = glCreateShader(program < GS_DK_VS_COUNT ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
	src = dk_glsl_program(program);
	glShaderSource(s_shader[program], 1, (const char* const*)&src, NULL);
	glCompileShader(s_shader[program]);
	free(src);
	glGetShaderiv(s_shader[program], GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		glGetShaderInfoLog(s_shader[program], sizeof(log), NULL, log);
		FAIL("program %u does not compile: %s", program, log);
	}
	return s_shader[program];
}

static GLuint link_of(uint32_t vs, uint32_t ps)
{
	GLuint* p = &s_linked[vs][ps].gl;
	char log[2048];
	GLint ok = 0, n = 0, i;
	if (*p)
		return *p;
	*p = glCreateProgram();
	glAttachShader(*p, shader_of(vs));
	glAttachShader(*p, shader_of(GS_DK_VS_COUNT + ps));
	glLinkProgram(*p);
	glGetProgramiv(*p, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		glGetProgramInfoLog(*p, sizeof(log), NULL, log);
		FAIL("programs %u and %u do not link: %s", vs, ps, log);
	}
	glGetProgramiv(*p, GL_ACTIVE_UNIFORMS, &n);
	for (i = 0; i < n; i++)
	{
		char name[128];
		GLint size, unit;
		GLenum type;
		glGetActiveUniform(*p, (GLuint)i, sizeof(name), NULL, &size, &type, name);
		if (type != GL_SAMPLER_2D)
			continue;
		glGetUniformiv(*p, glGetUniformLocation(*p, name), &unit);
		s_linked[vs][ps].reads[unit & 7] = 1;
	}
	return *p;
}

/* --- command lists -------------------------------------------------------- */

typedef enum
{
	C_BARRIER = 1, C_SHADERS, C_UBO, C_SSBO, C_TEXTURE, C_IMAGE_SET, C_SAMPLER_SET, C_TARGETS, C_RASTER, C_MS, C_COLOR,
	C_WRITE, C_BLEND, C_DEPTH, C_ATTRIB, C_VBSTATE, C_VB, C_IB, C_VIEWPORT, C_SWIZZLE, C_SCISSOR, C_LINE, C_CONST,
	C_STENCIL, C_CLEAR_COLOR, C_CLEAR_DS, C_DRAW, C_DRAW_INDEXED, C_COPY_IMAGE, C_BLIT, C_BUF_TO_IMAGE, C_IMAGE_TO_BUF
} op_t;

typedef struct view { uint32_t id; uint32_t level; } view_t;

typedef struct cmd
{
	op_t op;
	union
	{
		struct { int mode; uint32_t flags; } barrier;
		uint32_t shaders[2];
		struct { int stage; uint32_t id; DkBufExtents b; } buf;
		struct { uint32_t id; DkResHandle h; } tex;
		struct { DkGpuAddr at; uint32_t n; } set;
		struct { view_t color, depth; } targets;
		DkRasterizerState raster;
		DkMultisampleState ms;
		DkColorState color;
		DkColorWriteState write;
		DkBlendState blend;
		DkDepthStencilState depth;
		struct { DkVtxAttribState a[8]; uint32_t n; } attrib;
		DkVtxBufferState vbstate;
		struct { DkIdxFormat f; DkGpuAddr at; } ib;
		DkViewport viewport;
		DkViewportSwizzle swizzle;
		DkScissor scissor;
		float f[4];
		struct { uint8_t mask, ref, func; } stencil;
		struct { uint32_t mask; uint32_t data[4]; } clear_color;
		struct { int depth; float value; uint8_t mask, stencil; } clear_ds;
		struct { DkPrimitive prim; uint32_t count, first; int32_t base; } draw;
		struct { view_t src, dst; DkImageRect from, to; DkCopyBuf buf; uint32_t flags; } copy;
	} u;
} cmd_t;

struct tag_DkCmdBuf
{
	DkCmdBufMaker maker;
	cmd_t* c;
	uint32_t n, cap;
	uint32_t list_from[64];
	uint32_t lists;
	/* the command memory left, and the slices used since the clear */
	DkGpuAddr mem_at;
	uint32_t mem_left;
	slice_t used[64];
	uint32_t used_n;
	uint32_t used_submitted;
	uint32_t pieces; /* of deko3d's own memory, since the clear */
	bool copied;     /* in the list being recorded, since a full barrier */
};
static bool s_copied; /* by the list submitted last, with no full barrier after */

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const* m)
{
	DkCmdBuf b = (DkCmdBuf)calloc(1, sizeof(*b));
	b->maker = *m;
	return b;
}
void dkCmdBufDestroy(DkCmdBuf b) { free(b->c); free(b); }

void dkCmdBufAddMemory(DkCmdBuf b, DkMemBlock mem, uint32_t offset, uint32_t size)
{
	const DkGpuAddr at = (DkGpuAddr)(uintptr_t)mem->cpu + offset;
	unsigned i;
	CHECK(offset + size <= mem->size && !(offset % DK_CMDMEM_ALIGNMENT), "command memory past its block");
	CHECK((mem->flags & DkMemBlockFlags_CpuAccessMask) == DkMemBlockFlags_CpuUncached, "command memory the CPU caches");
	for (i = 0; i < s_slice_n; i++)
		CHECK(at >= s_slices[i].at + s_slices[i].size || s_slices[i].at >= at + size,
			"command memory given out again before submission %llu had finished", (unsigned long long)s_slices[i].serial);
	b->mem_at   = at;
	b->mem_left = size;
	b->pieces++;
	if (b->used_n < 64)
	{
		b->used[b->used_n].at   = at;
		b->used[b->used_n].size = size;
		b->used_n++;
	}
}

void dkCmdBufClear(DkCmdBuf b)
{
	b->n = b->lists = 0;
	b->used_n = b->used_submitted = 0;
	b->pieces = 0;
	b->mem_left = 0;
}

/* A command of about words 32-bit ones */
static cmd_t* add(DkCmdBuf b, op_t op, uint32_t words)
{
	cmd_t* c;
	if (b->mem_left < words * 4)
	{
		b->maker.cbAddMem(b->maker.userData, b, words * 4);
		CHECK(b->mem_left >= words * 4, "a command list ran out of memory");
	}
	b->mem_left -= b->mem_left < words * 4 ? b->mem_left : words * 4;
	if (b->n == b->cap)
		b->c = (cmd_t*)realloc(b->c, (b->cap = b->cap ? b->cap * 2 : 1024) * sizeof(cmd_t));
	c = &b->c[b->n++];
	memset(c, 0, sizeof(*c));
	c->op = op;
	if (op >= C_COPY_IMAGE)
		b->copied = true;
	return c;
}

/* (a list is the buffer and which of its lists) */
typedef struct list { DkCmdBuf b; uint32_t from, to; bool copied; } list_t;
static list_t s_lists[256];
static uint32_t s_list_at;

DkCmdList dkCmdBufFinishList(DkCmdBuf b)
{
	list_t* l = &s_lists[s_list_at++ % 256];
	/* 16 bytes each, and the list's first, entry and last */
	b->pieces += 3;
	CHECK(b->pieces <= 62, "%u pieces in a command buffer: dkCmdBufClear loses all but the last 62", b->pieces);
	l->copied = b->copied;
	b->copied = false;
	l->b      = b;
	l->from   = b->lists ? b->list_from[b->lists - 1] : 0;
	l->to     = b->n;
	if (b->lists < 64)
		b->list_from[b->lists++] = b->n;
	return (DkCmdList)l;
}

void dkCmdBufBarrier(DkCmdBuf b, DkBarrier mode, uint32_t flags)
{
	cmd_t* c = add(b, C_BARRIER, 8);
	c->u.barrier.mode  = mode;
	c->u.barrier.flags = flags;
	if (mode == DkBarrier_Full)
	{
		b->copied  = false;
		b->pieces += 2;
	}
}
void dkCmdBufBindShaders(DkCmdBuf b, uint32_t stages, DkShader const* const s[], uint32_t n)
{
	cmd_t* c = add(b, C_SHADERS, 40);
	CHECK(stages == DkStageFlag_GraphicsMask && n == 2, "shaders not bound as a vertex and a pixel one");
	CHECK(dkShaderIsValid(s[0]) && dkShaderIsValid(s[1]), "a shader that was not made");
	c->u.shaders[0] = ((const dk_shader_t*)s[0])->program;
	c->u.shaders[1] = ((const dk_shader_t*)s[1])->program;
	CHECK(c->u.shaders[0] < GS_DK_VS_COUNT && c->u.shaders[1] >= GS_DK_VS_COUNT, "shaders in the wrong places");
}
void dkCmdBufBindUniformBuffers(DkCmdBuf b, DkStage stage, uint32_t id, DkBufExtents const e[], uint32_t n)
{
	uint32_t i;
	for (i = 0; i < n; i++)
	{
		cmd_t* c = add(b, C_UBO, 6);
		CHECK(!(e[i].addr % DK_UNIFORM_BUF_ALIGNMENT) && e[i].size <= DK_UNIFORM_BUF_MAX_SIZE && in_a_block(e[i].addr, e[i].size),
			"a uniform buffer at %llx of %u", (unsigned long long)e[i].addr, e[i].size);
		c->u.buf.stage = stage;
		c->u.buf.id    = id + i;
		c->u.buf.b     = e[i];
	}
}
void dkCmdBufBindStorageBuffers(DkCmdBuf b, DkStage stage, uint32_t id, DkBufExtents const e[], uint32_t n)
{
	cmd_t* c = add(b, C_SSBO, 8);
	CHECK(n == 1 && stage == DkStage_Vertex && !(e[0].addr % 16) && in_a_block(e[0].addr, e[0].size), "a storage buffer");
	c->u.buf.stage = stage;
	c->u.buf.id    = id;
	c->u.buf.b     = e[0];
}
void dkCmdBufBindTextures(DkCmdBuf b, DkStage stage, uint32_t id, DkResHandle const h[], uint32_t n)
{
	uint32_t i;
	CHECK(stage == DkStage_Fragment, "a texture for another stage");
	for (i = 0; i < n; i++)
	{
		cmd_t* c = add(b, C_TEXTURE, 4);
		c->u.tex.id = id + i;
		c->u.tex.h  = h[i];
	}
}
void dkCmdBufBindImageDescriptorSet(DkCmdBuf b, DkGpuAddr at, uint32_t n)
{
	cmd_t* c = add(b, C_IMAGE_SET, 8);
	CHECK(!(at % DK_IMAGE_DESCRIPTOR_ALIGNMENT) && in_a_block(at, n * 32), "an image descriptor set");
	c->u.set.at = at;
	c->u.set.n  = n;
}
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf b, DkGpuAddr at, uint32_t n)
{
	cmd_t* c = add(b, C_SAMPLER_SET, 8);
	CHECK(!(at % DK_SAMPLER_DESCRIPTOR_ALIGNMENT) && in_a_block(at, n * 32), "a sampler descriptor set");
	c->u.set.at = at;
	c->u.set.n  = n;
}

static view_t view_of(DkImageView const* v, uint32_t need, const char* what)
{
	view_t r = {0, 0};
	const dk_image_t* l;
	if (!v)
		return r;
	l = (const dk_image_t*)v->pImage;
	CHECK((l->flags & need) == need, "%s an image not made for it", what);
	CHECK(v->mipLevelOffset < l->levels, "%s a level an image has not", what);
	r.id    = l->id;
	r.level = v->mipLevelOffset;
	return r;
}
void dkCmdBufBindRenderTargets(DkCmdBuf b, DkImageView const* const color[], uint32_t n, DkImageView const* depth)
{
	cmd_t* c = add(b, C_TARGETS, 50);
	CHECK(n <= 1, "%u colour targets", n);
	c->u.targets.color = view_of(n ? color[0] : NULL, DkImageFlags_UsageRender, "drawing into");
	c->u.targets.depth = view_of(depth, DkImageFlags_UsageRender, "drawing into");
	if (n)
		CHECK(!(format_of(((const dk_image_t*)color[0]->pImage)->format)->flags & DkImageFormatFlags_IsDepth), "a depth image as colour");
	if (depth)
		CHECK(format_of(((const dk_image_t*)depth->pImage)->format)->flags & DkImageFormatFlags_IsDepth, "a colour image as depth");
}
#define STATE(fn, op, words, type, field) \
	void fn(DkCmdBuf b, type const* s) { add(b, op, words)->u.field = *s; }
STATE(dkCmdBufBindRasterizerState, C_RASTER, 20, DkRasterizerState, raster)
STATE(dkCmdBufBindMultisampleState, C_MS, 20, DkMultisampleState, ms)
STATE(dkCmdBufBindColorState, C_COLOR, 12, DkColorState, color)
STATE(dkCmdBufBindColorWriteState, C_WRITE, 9, DkColorWriteState, write)
STATE(dkCmdBufBindDepthStencilState, C_DEPTH, 20, DkDepthStencilState, depth)
static DkBlendState b_blend;
void dkCmdBufBindBlendStates(DkCmdBuf b, uint32_t id, DkBlendState const s[], uint32_t n)
{
	CHECK(id == 0 && n == 1, "a blend state for target %u", id);
	b_blend = s[0];
#ifndef __SWITCH2__
	/* deko3d 0.5.0's fault: the alpha gets the colour's destination factor */
	b_blend.dstAlphaBlendFactor = s[0].dstColorBlendFactor;
#endif
	add(b, C_BLEND, 8)->u.blend = b_blend;
}
/* Only what puts that right: the 3D engine's IndependentBlend[0].FuncAlphaDst */
void dkCmdBufReplayCmds(DkCmdBuf b, const uint32_t* words, uint32_t n)
{
	CHECK(n == 2 && words[0] == 0x20010786u, "%u words of commands replayed, the first %08x", n, words[0]);
	b_blend.dstAlphaBlendFactor = (DkBlendFactor)((words[1] & 0x1fu) | ((words[1] & 0xc000u) ? 0x20u : 0u));
	add(b, C_BLEND, 2)->u.blend = b_blend;
}
void dkCmdBufBindVtxAttribState(DkCmdBuf b, DkVtxAttribState const a[], uint32_t n)
{
	cmd_t* c = add(b, C_ATTRIB, 20);
	CHECK(n <= 8, "%u vertex attributes", n);
	memcpy(c->u.attrib.a, a, n * sizeof(*a));
	c->u.attrib.n = n;
}
void dkCmdBufBindVtxBufferState(DkCmdBuf b, DkVtxBufferState const s[], uint32_t n)
{
	CHECK(n == 1, "%u vertex buffers", n);
	add(b, C_VBSTATE, 4)->u.vbstate = s[0];
}
void dkCmdBufBindVtxBuffers(DkCmdBuf b, uint32_t id, DkBufExtents const e[], uint32_t n)
{
	CHECK(id == 0 && n == 1 && in_a_block(e[0].addr, e[0].size), "a vertex buffer");
	add(b, C_VB, 6)->u.buf.b = e[0];
}
void dkCmdBufBindIdxBuffer(DkCmdBuf b, DkIdxFormat f, DkGpuAddr at)
{
	cmd_t* c = add(b, C_IB, 6);
	CHECK(f == DkIdxFormat_Uint16 && !(at % 2), "an index buffer");
	c->u.ib.f  = f;
	c->u.ib.at = at;
}
void dkCmdBufSetViewports(DkCmdBuf b, uint32_t id, DkViewport const v[], uint32_t n)
{
	CHECK(id == 0 && n == 1, "a viewport");
	add(b, C_VIEWPORT, 12)->u.viewport = v[0];
}
void dkCmdBufSetViewportSwizzles(DkCmdBuf b, uint32_t id, DkViewportSwizzle const s[], uint32_t n)
{
	CHECK(id == 0 && n == 1, "a viewport swizzle");
	add(b, C_SWIZZLE, 2)->u.swizzle = s[0];
}
void dkCmdBufSetScissors(DkCmdBuf b, uint32_t id, DkScissor const s[], uint32_t n)
{
	CHECK(id == 0 && n == 1, "a scissor");
	CHECK(s[0].x + s[0].width <= 0xFFFF && s[0].y + s[0].height <= 0xFFFF, "a scissor of %u+%u, %u+%u", s[0].x, s[0].width,
		s[0].y, s[0].height);
	add(b, C_SCISSOR, 3)->u.scissor = s[0];
}
void dkCmdBufSetLineWidth(DkCmdBuf b, float w) { add(b, C_LINE, 4)->u.f[0] = w; }
void dkCmdBufSetPrimitiveRestart(DkCmdBuf b, bool on, uint32_t i) { (void)b; (void)i; CHECK(!on, "primitive restart"); }
void dkCmdBufSetBlendConst(DkCmdBuf b, float r, float g, float bl, float a)
{
	cmd_t* c = add(b, C_CONST, 5);
	c->u.f[0] = r;
	c->u.f[1] = g;
	c->u.f[2] = bl;
	c->u.f[3] = a;
}
void dkCmdBufSetStencil(DkCmdBuf b, DkFace face, uint8_t mask, uint8_t ref, uint8_t func)
{
	cmd_t* c = add(b, C_STENCIL, 8);
	CHECK(face == DkFace_FrontAndBack, "the stencil of one face");
	c->u.stencil.mask = mask;
	c->u.stencil.ref  = ref;
	c->u.stencil.func = func;
}
void dkCmdBufClearColor(DkCmdBuf b, uint32_t id, uint32_t mask, const void* data)
{
	cmd_t* c = add(b, C_CLEAR_COLOR, 12);
	CHECK(id == 0, "a clear of target %u", id);
	c->u.clear_color.mask = mask;
	memcpy(c->u.clear_color.data, data, 16);
}
void dkCmdBufClearDepthStencil(DkCmdBuf b, bool depth, float value, uint8_t mask, uint8_t stencil)
{
	cmd_t* c = add(b, C_CLEAR_DS, 13);
	c->u.clear_ds.depth   = depth;
	c->u.clear_ds.value   = value;
	c->u.clear_ds.mask    = mask;
	c->u.clear_ds.stencil = stencil;
}
void dkCmdBufDraw(DkCmdBuf b, DkPrimitive prim, uint32_t count, uint32_t instances, uint32_t first, uint32_t base)
{
	cmd_t* c = add(b, C_DRAW, 7);
	CHECK(instances == 1 && base == 0, "instances");
	c->u.draw.prim  = prim;
	c->u.draw.count = count;
	c->u.draw.first = first;
}
void dkCmdBufDrawIndexed(DkCmdBuf b, DkPrimitive prim, uint32_t count, uint32_t instances, uint32_t first, int32_t base,
	uint32_t base_instance)
{
	cmd_t* c = add(b, C_DRAW_INDEXED, 8);
	CHECK(instances == 1 && base_instance == 0, "instances");
	c->u.draw.prim  = prim;
	c->u.draw.count = count;
	c->u.draw.first = first;
	c->u.draw.base  = base;
}

static void check_rect(view_t v, DkImageRect const* r, const char* what)
{
	const image_t* im = v.id < s_image_n ? s_images[v.id] : NULL;
	CHECK(r->width && r->height && r->depth == 1 && r->z == 0, "%s of no size", what);
	/* (against the whole image, whatever the level: as deko3d has it) */
	if (im)
		CHECK(r->x + r->width <= im->w && r->y + r->height <= im->h, "%s of %u,%u %ux%u of an image of %ux%u", what, r->x,
			r->y, r->width, r->height, im->w, im->h);
}
static cmd_t* add_copy(DkCmdBuf b, op_t op, view_t src, view_t dst, DkImageRect const* from, DkImageRect const* to, uint32_t flags)
{
	cmd_t* c = add(b, op, 40);
	c->u.copy.src   = src;
	c->u.copy.dst   = dst;
	c->u.copy.flags = flags;
	if (from)
		check_rect(src, from, "a copy"), c->u.copy.from = *from;
	if (to)
		check_rect(dst, to, "a copy"), c->u.copy.to = *to;
	return c;
}
void dkCmdBufCopyImage(DkCmdBuf b, DkImageView const* src, DkImageRect const* from, DkImageView const* dst, DkImageRect const* to, uint32_t flags)
{
	CHECK(((const dk_image_t*)src->pImage)->format == ((const dk_image_t*)dst->pImage)->format, "a copy between formats");
	CHECK(from->width == to->width && from->height == to->height, "a copy that scales");
	add_copy(b, C_COPY_IMAGE, view_of(src, 0, "copying"), view_of(dst, 0, "copying"), from, to, flags);
}
void dkCmdBufBlitImage(DkCmdBuf b, DkImageView const* src, DkImageRect const* from, DkImageView const* dst, DkImageRect const* to, uint32_t flags, uint32_t factor)
{
	(void)factor;
	add_copy(b, C_BLIT, view_of(src, DkImageFlags_Usage2DEngine, "blitting"), view_of(dst, DkImageFlags_Usage2DEngine, "blitting"), from, to, flags);
}
void dkCmdBufCopyBufferToImage(DkCmdBuf b, DkCopyBuf const* src, DkImageView const* dst, DkImageRect const* to, uint32_t flags)
{
	view_t none = {0, 0};
	const format_t* f = format_of(((const dk_image_t*)dst->pImage)->format);
	const uint32_t rows = (to->height + f->block - 1) / f->block;
	CHECK(in_a_block(src->addr, src->rowLength * (rows - 1) + (to->width + f->block - 1) / f->block * f->bytes), "an upload from no memory");
	add_copy(b, C_BUF_TO_IMAGE, none, view_of(dst, 0, "uploading into"), NULL, to, flags)->u.copy.buf = *src;
}
void dkCmdBufCopyImageToBuffer(DkCmdBuf b, DkImageView const* src, DkImageRect const* from, DkCopyBuf const* dst, uint32_t flags)
{
	view_t none = {0, 0};
	CHECK(in_a_block(dst->addr, dst->rowLength * from->height), "a readback into no memory");
	add_copy(b, C_IMAGE_TO_BUF, view_of(src, 0, "reading back"), none, from, NULL, flags)->u.copy.buf = *dst;
}

/* --- the queue ------------------------------------------------------------ */

static struct
{
	uint32_t vs, ps;
	DkBufExtents ubo[2][16];
	DkBufExtents ssbo, vb;
	DkResHandle tex[8];
	DkGpuAddr image_set, sampler_set, ib;
	uint32_t image_n, sampler_n;
	view_t color, depth;
	DkRasterizerState raster;
	DkColorState color_state;
	DkColorWriteState write;
	DkBlendState blend;
	DkDepthStencilState ds;
	DkVtxAttribState attrib[8];
	uint32_t attribs;
	DkVtxBufferState vbstate;
	DkViewport viewport;
	int flipped;
	DkScissor scissor;
	float line, constant[4];
	uint8_t stencil_mask, stencil_ref, stencil_func;
} q;

static GLuint s_fbo, s_fbo2[2], s_vao, s_buf[2][16], s_vbuf, s_ibuf, s_sbuf;
struct tag_DkQueue { int dummy; };
static struct tag_DkQueue s_queue;

DkQueue dkQueueCreate(DkQueueMaker const* m)
{
	CHECK(m->flags & DkQueueFlags_Graphics, "a queue that cannot draw");
	CHECK(!(m->commandMemorySize % DK_MEMBLOCK_ALIGNMENT) && !(m->perWarpScratchMemorySize % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT), "a queue's memory");
	memset(&q, 0, sizeof(q));
	q.scissor.width = q.scissor.height = 0xFFFF;
	return &s_queue;
}
void dkQueueDestroy(DkQueue o) { (void)o; }
bool dkQueueIsInErrorState(DkQueue o) { (void)o; return false; }
void dkQueueWaitFence(DkQueue o, DkFence* f) { (void)o; (void)f; }
void dkQueueSignalFence(DkQueue o, DkFence* f, bool flush)
{
	fence_t* x = (fence_t*)f;
	(void)o;
	CHECK(!s_copied, "a fence behind copies with no full barrier between");
	x->serial = ++s_signalled;
	x->valid  = 1;
	x->flush  = flush;
	dkgl_submissions++;
	if (s_signalled > LAG)
		complete(s_signalled - LAG);
}
void dkQueueFlush(DkQueue o) { (void)o; s_flushed = s_signalled; }
void dkQueueWaitIdle(DkQueue o) { DkFence f; dkQueueSignalFence(o, &f, true); dkQueueFlush(o); complete(s_signalled); }

/* An image about to be read, or written, by a draw or a copy */
static void order(image_t* im, int writes, int copies, const char* what)
{
	if (!im)
		return;
	if (copies)
	{
		CHECK(!im->drawn && (!im->copied || (copies == 1 && im->copied == 1)),
			"%s an image %s since the last full barrier", what, im->drawn ? "drawn into" : "copied into");
		CHECK(!writes || !(im->sampled & 4), "%s an image read since the last full barrier", what);
	}
	else
	{
		CHECK(!im->copied, "%s an image copied into since the last full barrier", what);
		if (!writes)
			CHECK(!(im->drawn & 1), "%s an image drawn into since the last barrier", what);
		else
			CHECK(!(im->sampled & 3), "%s an image read since the last barrier", what);
	}
	if (writes)
		CHECK(im->frontend < 0, "%s the frame the frontend has", what);
}

static void settle(int full)
{
	uint32_t i;
	for (i = s_live_first; i < s_image_n; i++)
	{
		image_t* im = s_images[i];
		if (!im)
			continue;
		/* (a barrier for the draws alone leaves a copy unordered, what a
		 * copy reads, and the draws with the copies after them) */
		if (full)
			im->drawn = im->copied = im->sampled = 0;
		else
		{
			im->drawn &= 2;
			im->sampled &= 6;
		}
	}
}

static GLenum compare_of(unsigned c)
{
	static const GLenum t[] = {0, GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
	return t[c];
}
static GLenum stencil_op_of(unsigned c)
{
	static const GLenum t[] = {0, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
	return t[c];
}
static GLenum factor_of(unsigned f)
{
	switch (f)
	{
		case DkBlendFactor_Zero: return GL_ZERO;
		case DkBlendFactor_One: return GL_ONE;
		case DkBlendFactor_SrcColor: return GL_SRC_COLOR;
		case DkBlendFactor_InvSrcColor: return GL_ONE_MINUS_SRC_COLOR;
		case DkBlendFactor_SrcAlpha: return GL_SRC_ALPHA;
		case DkBlendFactor_InvSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
		case DkBlendFactor_DstAlpha: return GL_DST_ALPHA;
		case DkBlendFactor_InvDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
		case DkBlendFactor_DstColor: return GL_DST_COLOR;
		case DkBlendFactor_InvDstColor: return GL_ONE_MINUS_DST_COLOR;
		case DkBlendFactor_Src1Color: return GL_SRC1_COLOR;
		case DkBlendFactor_InvSrc1Color: return GL_ONE_MINUS_SRC1_COLOR;
		case DkBlendFactor_Src1Alpha: return GL_SRC1_ALPHA;
		case DkBlendFactor_InvSrc1Alpha: return GL_ONE_MINUS_SRC1_ALPHA;
		case DkBlendFactor_ConstColor: return GL_CONSTANT_COLOR;
		case DkBlendFactor_InvConstColor: return GL_ONE_MINUS_CONSTANT_COLOR;
		default: break;
	}
	FAIL("blend factor %u", f);
	return GL_ONE;
}
static GLenum blend_op_of(unsigned o)
{
	static const GLenum t[] = {0, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
	return t[o];
}

static void bind_targets(image_t** color, image_t** depth)
{
	*color = q.color.id ? image_of(q.color.id, "a draw into") : NULL;
	*depth = q.depth.id ? image_of(q.depth.id, "a draw into") : NULL;
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_fbo);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *color ? (*color)->tex : 0, 0);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, *depth ? (*depth)->tex : 0, 0);
	CHECK(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "targets that do not go together");
	glEnable(GL_SCISSOR_TEST);
	glScissor((GLint)q.scissor.x, (GLint)q.scissor.y, (GLsizei)q.scissor.width, (GLsizei)q.scissor.height);
}

static void set_textures(void)
{
	const uint8_t* reads = s_linked[q.vs][q.ps].reads;
	uint32_t i;
	for (i = 0; i < 8; i++)
	{
		static const GLint sw[] = {GL_ZERO, GL_ONE, GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
		const uint32_t image = q.tex[i] & 0xFFFFF, sampler = q.tex[i] >> 20;
		dk_descriptor_t d;
		dk_sampler_t s;
		image_t* im;
		GLint swizzle[4];
		int k;
		if (!reads[i])
			continue;
		if (image >= q.image_n || sampler >= q.sampler_n)
		{
			FAIL("texture %u is descriptor %u of %u, sampler %u of %u", i, image, q.image_n, sampler, q.sampler_n);
			continue;
		}
		hold(q.image_set + image * 32, 32, "an image descriptor");
		memcpy(&d, (const void*)(uintptr_t)(q.image_set + image * 32), sizeof(d));
		memcpy(&s, (const void*)(uintptr_t)(q.sampler_set + sampler * 32), sizeof(s));
		CHECK(d.magic == DESCRIPTOR_MAGIC && s.magic == SAMPLER_MAGIC, "texture %u has no descriptor", i);
		im = image_of(d.id, "a draw reading");
		if (!im || s.magic != SAMPLER_MAGIC)
			continue;
		order(im, 0, 0, "a draw reads");
		for (k = 0; k < 4; k++)
			swizzle[k] = sw[d.swizzle[k]];
		glTextureParameteriv(im->tex, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
		if (format_of(im->format)->flags & DkImageFormatFlags_IsDepth)
			glTextureParameteri(im->tex, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
		glBindTextureUnit(i, im->tex);
		glBindSampler(i, s_sampler[s.id].gl);
	}
}
/* (marked once the draw's own order is checked: a draw may read what it
 * draws into, after a barrier) */
static void mark_textures(void)
{
	const uint8_t* reads = s_linked[q.vs][q.ps].reads;
	uint32_t i;
	for (i = 0; i < 8; i++)
	{
		dk_descriptor_t d;
		if (!reads[i])
			continue;
		memcpy(&d, (const void*)(uintptr_t)(q.image_set + (q.tex[i] & 0xFFFFF) * 32), sizeof(d));
		if (d.id < s_image_n && s_images[d.id])
			s_images[d.id]->sampled |= 1 | 4;
	}
}

static void set_buffers(void)
{
	GLint n = 0, i;
	const GLuint p = s_linked[q.vs][q.ps].gl;
	glGetProgramiv(p, GL_ACTIVE_UNIFORM_BLOCKS, &n);
	for (i = 0; i < n; i++)
	{
		GLint binding = 0, size = 0, in_vs = 0;
		const DkBufExtents* e;
		int stage;
		glGetActiveUniformBlockiv(p, (GLuint)i, GL_UNIFORM_BLOCK_BINDING, &binding);
		glGetActiveUniformBlockiv(p, (GLuint)i, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
		glGetActiveUniformBlockiv(p, (GLuint)i, GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER, &in_vs);
		/* (a console binds each stage's; in GL they share the numbers, and
		 * here the key is the only block both read) */
		stage = in_vs ? 0 : 1;
		e     = &q.ubo[stage][binding];
		if (e->size < (uint32_t)size || !in_a_block(e->addr, e->size))
		{
			FAIL("programs %u and %u read %d bytes of uniform block %d, and %u are bound", q.vs, q.ps, size, binding, e->size);
			continue;
		}
		if (binding == 2 && in_vs)
			CHECK(!q.ubo[1][2].addr || !memcmp((const void*)(uintptr_t)q.ubo[1][2].addr, (const void*)(uintptr_t)e->addr, 32),
				"the two stages' keys differ");
		hold(e->addr, (uint32_t)size, "uniforms");
		glNamedBufferData(s_buf[stage][binding], size, (const void*)(uintptr_t)e->addr, GL_STREAM_DRAW);
		glBindBufferBase(GL_UNIFORM_BUFFER, (GLuint)binding, s_buf[stage][binding]);
	}
}

static void draw(const cmd_t* c)
{
	static const GLenum prims[] = {GL_POINTS, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP};
	image_t *color, *depth;
	const GLenum prim = prims[c->u.draw.prim];
	const DkDepthStencilState* d = &q.ds;
	const int indexed = c->op == C_DRAW_INDEXED;
	uint32_t i, first, count, base;
	const uint32_t vertex_expand = q.vs >= GS_DK_VS_TFX ? (q.vs - GS_DK_VS_TFX) % 4 : 0;

	dkgl_draws++;
	dkgl_program_used[q.vs] = 1;
	dkgl_program_used[GS_DK_VS_COUNT + q.ps] = 1;
	CHECK(q.flipped, "clip space the wrong way up for a device whose origin is the upper left");
	CHECK(q.viewport.width > 0, "no viewport");
	CHECK(q.raster.cullMode == DkFace_None && q.raster.provokingVertex == DkProvokingVertex_Last && q.raster.rasterizerEnable, "the rasterizer's state");
	bind_targets(&color, &depth);
	glUseProgram(link_of(q.vs, q.ps));
	set_textures();
	set_buffers();

	/* its writes: colour unless masked, depth and stencil as they are set */
	if (color && (q.write.masks & 0xF))
	{
		order(color, 1, 0, "a draw writes");
		color->drawn = 1 | 2;
	}
	if (depth && (d->depthTestEnable || d->stencilTestEnable))
	{
		const int writes = (d->depthTestEnable && d->depthWriteEnable)
			|| (d->stencilTestEnable && d->stencilFrontPassOp != DkStencilOp_Keep);
		if (writes)
			order(depth, 1, 0, "a draw writes");
		else
			CHECK(!depth->copied, "a draw tests a depth buffer copied into since the last full barrier");
		if (writes)
			depth->drawn = 1 | 2;
		else
			depth->sampled |= 4; /* (which draws into it are in order with) */
	}
	mark_textures();

	glViewport((GLint)q.viewport.x, (GLint)q.viewport.y, (GLsizei)q.viewport.width, (GLsizei)q.viewport.height);
	glColorMask(q.write.masks & 1, (q.write.masks >> 1) & 1, (q.write.masks >> 2) & 1, (q.write.masks >> 3) & 1);
	if (q.color_state.blendEnableMask & 1)
	{
		glEnable(GL_BLEND);
		glBlendEquationSeparate(blend_op_of(q.blend.colorBlendOp), blend_op_of(q.blend.alphaBlendOp));
		glBlendFuncSeparate(factor_of(q.blend.srcColorBlendFactor), factor_of(q.blend.dstColorBlendFactor),
			factor_of(q.blend.srcAlphaBlendFactor), factor_of(q.blend.dstAlphaBlendFactor));
		glBlendColor(q.constant[0], q.constant[1], q.constant[2], q.constant[3]);
	}
	else
		glDisable(GL_BLEND);
	if (d->depthTestEnable)
	{
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(compare_of(d->depthCompareOp));
		glDepthMask((GLboolean)d->depthWriteEnable);
	}
	else
		glDisable(GL_DEPTH_TEST);
	if (d->stencilTestEnable)
	{
		glEnable(GL_STENCIL_TEST);
		glStencilMask(q.stencil_mask);
		glStencilFunc(compare_of(d->stencilFrontCompareOp), q.stencil_ref, q.stencil_func);
		glStencilOp(stencil_op_of(d->stencilFrontFailOp), stencil_op_of(d->stencilFrontDepthFailOp),
			stencil_op_of(d->stencilFrontPassOp));
	}
	else
		glDisable(GL_STENCIL_TEST);
	glLineWidth(q.line);

	/* the vertices it reads, and no more */
	first = c->u.draw.first;
	count = c->u.draw.count;
	base  = 0;
	if (indexed)
	{
		const uint16_t* idx = (const uint16_t*)(uintptr_t)(q.ib + (DkGpuAddr)c->u.draw.first * 2);
		uint32_t lo = 0xFFFF, hi = 0;
		if (!count || !in_a_block(q.ib + (DkGpuAddr)c->u.draw.first * 2, count * 2))
		{
			CHECK(!count, "indices of no memory");
			return;
		}
		hold(q.ib + (DkGpuAddr)c->u.draw.first * 2, count * 2, "indices");
		for (i = 0; i < count; i++)
		{
			lo = idx[i] < lo ? idx[i] : lo;
			hi = idx[i] > hi ? idx[i] : hi;
		}
		glNamedBufferData(s_ibuf, count * 2, idx, GL_STREAM_DRAW);
		glVertexArrayElementBuffer(s_vao, s_ibuf);
		first = (uint32_t)((int32_t)lo + c->u.draw.base);
		base  = lo;
		i     = hi - lo + 1;
	}
	else
		i = count;
	if (vertex_expand)
	{
		CHECK(q.ssbo.size && in_a_block(q.ssbo.addr, q.ssbo.size), "no vertices for the shader to load");
		hold(q.ssbo.addr, q.ssbo.size, "vertices");
		glNamedBufferData(s_sbuf, q.ssbo.size, (const void*)(uintptr_t)q.ssbo.addr, GL_STREAM_DRAW);
		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, s_sbuf);
		glNamedBufferData(s_vbuf, (GLsizeiptr)i * 32, NULL, GL_STREAM_DRAW);
		CHECK(c->u.draw.base == 0, "expanded vertices counted from %d", c->u.draw.base);
	}
	else if ((uint64_t)(first + i) * q.vbstate.stride > q.vb.size)
	{
		FAIL("vertices %u to %u of a buffer of %u", first, first + i, q.vb.size / q.vbstate.stride);
		return;
	}
	else
	{
		hold(q.vb.addr + (DkGpuAddr)first * q.vbstate.stride, i * q.vbstate.stride, "vertices");
		glNamedBufferData(s_vbuf, (GLsizeiptr)i * q.vbstate.stride,
			(const void*)(uintptr_t)(q.vb.addr + (DkGpuAddr)first * q.vbstate.stride), GL_STREAM_DRAW);
	}
	for (i = 0; i < q.attribs; i++)
	{
		const DkVtxAttribState* a = &q.attrib[i];
		const GLint n = a->size == DkVtxAttribSize_1x32 ? 1 : (a->size == DkVtxAttribSize_4x8 ? 4 : 2);
		const int integer = a->type == DkVtxAttribType_Uint;
		const GLenum t = a->type == DkVtxAttribType_Float ? GL_FLOAT
			: (a->size == DkVtxAttribSize_4x8 ? GL_UNSIGNED_BYTE : a->size == DkVtxAttribSize_2x16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT);
		if (integer)
			glVertexArrayAttribIFormat(s_vao, i, n, t, a->offset);
		else
			glVertexArrayAttribFormat(s_vao, i, n, t, a->type == DkVtxAttribType_Unorm, a->offset);
		glVertexArrayAttribBinding(s_vao, i, 0);
		glEnableVertexArrayAttrib(s_vao, i);
	}
	glVertexArrayVertexBuffer(s_vao, 0, s_vbuf, 0, (GLsizei)q.vbstate.stride);
	glBindVertexArray(s_vao);
	if (indexed)
		glDrawElementsBaseVertex(prim, (GLsizei)count, GL_UNSIGNED_SHORT, NULL, vertex_expand ? 0 : -(GLint)base);
	else
		glDrawArrays(prim, 0, (GLsizei)count);
}

static void copy(const cmd_t* c)
{
	const DkImageRect *from = &c->u.copy.from, *to = &c->u.copy.to;
	image_t* src = c->u.copy.src.id ? image_of(c->u.copy.src.id, "a copy") : NULL;
	image_t* dst = c->u.copy.dst.id ? image_of(c->u.copy.dst.id, "a copy") : NULL;
	/* (llvmpipe may copy from before a draw still in flight) */
	glFinish();
	order(src, 0, c->op == C_BLIT ? 2 : 1, "a copy reads");
	order(dst, 1, c->op == C_BLIT ? 2 : 1, "a copy writes");
	switch (c->op)
	{
		case C_COPY_IMAGE:
			if (src && dst)
				glCopyImageSubData(src->tex, GL_TEXTURE_2D, (GLint)c->u.copy.src.level, (GLint)from->x, (GLint)from->y, 0, dst->tex,
					GL_TEXTURE_2D, (GLint)c->u.copy.dst.level, (GLint)to->x, (GLint)to->y, 0, (GLsizei)from->width,
					(GLsizei)from->height, 1);
			break;
		case C_BLIT:
			if (src && dst)
			{
				glNamedFramebufferTexture(s_fbo2[0], GL_COLOR_ATTACHMENT0, src->tex, (GLint)c->u.copy.src.level);
				glNamedFramebufferTexture(s_fbo2[1], GL_COLOR_ATTACHMENT0, dst->tex, (GLint)c->u.copy.dst.level);
				glDisable(GL_SCISSOR_TEST);
				glColorMask(1, 1, 1, 1);
				glBlitNamedFramebuffer(s_fbo2[0], s_fbo2[1], (GLint)from->x, (GLint)from->y, (GLint)(from->x + from->width),
					(GLint)(from->y + from->height), (GLint)to->x, (GLint)to->y, (GLint)(to->x + to->width),
					(GLint)(to->y + to->height), GL_COLOR_BUFFER_BIT, (c->u.copy.flags & DkBlitFlag_FilterLinear) ? GL_LINEAR : GL_NEAREST);
			}
			break;
		case C_BUF_TO_IMAGE:
			if (dst)
			{
				const format_t* f   = format_of(dst->format);
				const uint32_t rows = (to->height + f->block - 1) / f->block;
				const uint32_t row  = (to->width + f->block - 1) / f->block * f->bytes;
				const uint32_t pitch = c->u.copy.buf.rowLength ? c->u.copy.buf.rowLength : row;
				uint8_t* packed = (uint8_t*)malloc((size_t)row * rows);
				uint32_t y;
				hold(c->u.copy.buf.addr, pitch * (rows - 1) + row, "an upload's texels");
				for (y = 0; y < rows; y++)
					memcpy(packed + (size_t)y * row, (const uint8_t*)(uintptr_t)c->u.copy.buf.addr + (size_t)y * pitch, row);
				glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
				if (f->block > 1)
					glCompressedTextureSubImage2D(dst->tex, (GLint)c->u.copy.dst.level, (GLint)to->x, (GLint)to->y, (GLsizei)to->width,
						(GLsizei)to->height, f->internal, (GLsizei)(row * rows), packed);
				else
					glTextureSubImage2D(dst->tex, (GLint)c->u.copy.dst.level, (GLint)to->x, (GLint)to->y, (GLsizei)to->width,
						(GLsizei)to->height, f->format, f->type, packed);
				free(packed);
			}
			break;
		case C_IMAGE_TO_BUF:
			if (src)
			{
				const format_t* f = format_of(src->format);
				written_t* w;
				if (s_written_n == s_written_cap)
					s_written = (written_t*)realloc(s_written, (s_written_cap = s_written_cap ? s_written_cap * 2 : 64) * sizeof(*s_written));
				w         = &s_written[s_written_n++];
				w->serial = s_signalled + 1;
				w->at     = (uint8_t*)(uintptr_t)c->u.copy.buf.addr;
				w->row    = from->width * f->bytes;
				w->rows   = from->height;
				w->pitch  = c->u.copy.buf.rowLength;
				w->data   = (uint8_t*)malloc((size_t)w->row * w->rows);
				glPixelStorei(GL_PACK_ALIGNMENT, 1);
				glGetTextureSubImage(src->tex, (GLint)c->u.copy.src.level, (GLint)from->x, (GLint)from->y, 0, (GLsizei)from->width,
					(GLsizei)from->height, 1, f->format, f->type, (GLsizei)(w->row * w->rows), w->data);
			}
			break;
		default:
			break;
	}
	if (src)
		src->sampled |= 2;
	if (dst)
		dst->copied = c->op == C_BLIT ? 2 : 1;
}

static void run(const cmd_t* c)
{
	image_t *color, *depth;
	GLenum e;
	switch (c->op)
	{
		case C_BARRIER:
			CHECK(c->u.barrier.mode != DkBarrier_None && c->u.barrier.mode != DkBarrier_Tiles, "a barrier of nothing");
			dkgl_barriers++;
			if (c->u.barrier.mode == DkBarrier_Full)
				dkgl_full_barriers++;
			settle(c->u.barrier.mode == DkBarrier_Full);
			glTextureBarrier();
			break;
		case C_SHADERS:     q.vs = c->u.shaders[0]; q.ps = c->u.shaders[1] - GS_DK_VS_COUNT; break;
		case C_UBO:         q.ubo[c->u.buf.stage == DkStage_Vertex ? 0 : 1][c->u.buf.id & 15] = c->u.buf.b; break;
		case C_SSBO:        CHECK(c->u.buf.id == 2, "a storage buffer at %u", c->u.buf.id); q.ssbo = c->u.buf.b; break;
		case C_TEXTURE:     q.tex[c->u.tex.id & 7] = c->u.tex.h; break;
		case C_IMAGE_SET:   q.image_set = c->u.set.at; q.image_n = c->u.set.n; break;
		case C_SAMPLER_SET: q.sampler_set = c->u.set.at; q.sampler_n = c->u.set.n; break;
		case C_TARGETS:     q.color = c->u.targets.color; q.depth = c->u.targets.depth; break;
		case C_RASTER:      q.raster = c->u.raster; break;
		case C_MS:          CHECK(c->u.ms.mode == DkMsMode_1x, "multisampling"); break;
		case C_COLOR:       q.color_state = c->u.color; CHECK(c->u.color.logicOp == DkLogicOp_Copy && c->u.color.alphaCompareOp == DkCompareOp_Always, "the colour state"); break;
		case C_WRITE:       q.write = c->u.write; break;
		case C_BLEND:       q.blend = c->u.blend; break;
		case C_DEPTH:       q.ds = c->u.depth; break;
		case C_ATTRIB:      memcpy(q.attrib, c->u.attrib.a, sizeof(q.attrib)); q.attribs = c->u.attrib.n; break;
		case C_VBSTATE:     q.vbstate = c->u.vbstate; break;
		case C_VB:          q.vb = c->u.buf.b; break;
		case C_IB:          q.ib = c->u.ib.at; break;
		case C_VIEWPORT:    q.viewport = c->u.viewport; break;
		case C_SWIZZLE:
			q.flipped = c->u.swizzle.y == DkSwizzle_NegativeY;
			CHECK(c->u.swizzle.x == DkSwizzle_PositiveX && c->u.swizzle.z == DkSwizzle_PositiveZ && c->u.swizzle.w == DkSwizzle_PositiveW, "a viewport swizzle");
			break;
		case C_SCISSOR:     q.scissor = c->u.scissor; break;
		case C_LINE:        q.line = c->u.f[0]; break;
		case C_CONST:       memcpy(q.constant, c->u.f, sizeof(q.constant)); break;
		case C_STENCIL:     q.stencil_mask = c->u.stencil.mask; q.stencil_ref = c->u.stencil.ref; q.stencil_func = c->u.stencil.func; break;
		case C_CLEAR_COLOR:
			bind_targets(&color, &depth);
			CHECK(color, "a clear of no target");
			if (!color)
				break;
			order(color, 1, 0, "a clear writes");
			color->drawn = 1 | 2;
			glColorMask(c->u.clear_color.mask & 1, (c->u.clear_color.mask >> 1) & 1, (c->u.clear_color.mask >> 2) & 1, (c->u.clear_color.mask >> 3) & 1);
			if (format_of(color->format)->flags & DkImageFormatFlags_IsInt)
				glClearBufferuiv(GL_COLOR, 0, c->u.clear_color.data);
			else
				glClearBufferfv(GL_COLOR, 0, (const GLfloat*)c->u.clear_color.data);
			break;
		case C_CLEAR_DS:
		{
			const GLint stencil = c->u.clear_ds.stencil;
			bind_targets(&color, &depth);
			CHECK(depth, "a clear of no depth buffer");
			if (!depth)
				break;
			order(depth, 1, 0, "a clear writes");
			depth->drawn = 1 | 2;
			glDepthMask(1);
			glStencilMask(c->u.clear_ds.mask);
			if (c->u.clear_ds.depth)
				glClearBufferfv(GL_DEPTH, 0, &c->u.clear_ds.value);
			if (c->u.clear_ds.mask)
				glClearBufferiv(GL_STENCIL, 0, &stencil);
			break;
		}
		case C_DRAW:
		case C_DRAW_INDEXED:
			draw(c);
			break;
		default:
			copy(c);
			break;
	}
	while ((e = glGetError()) != GL_NO_ERROR)
		FAIL("GL error %x of command %d (programs %u, %u)", e, (int)c->op, q.vs, q.ps);
}

void dkQueueSubmitCommands(DkQueue o, DkCmdList list)
{
	const list_t* l = (const list_t*)list;
	uint32_t i;
	(void)o;
	s_copied = l->copied;
	for (i = l->from; i < l->to; i++)
		run(&l->b->c[i]);
	/* its command memory is the GPU's until it has finished */
	for (; l->b->used_submitted < l->b->used_n; l->b->used_submitted++)
		if (s_slice_n < 4096)
		{
			s_slices[s_slice_n]        = l->b->used[l->b->used_submitted];
			s_slices[s_slice_n].serial = s_signalled + 1;
			s_slice_n++;
		}
}

void dkMemBlockDestroy(DkMemBlock b)
{
	int i;
	uint32_t k;
	CHECK(s_completed == s_signalled, "a memory block let go of with submissions not finished");
	for (k = s_live_first; k < s_image_n; k++)
		if (s_images[k] && s_images[k]->at >= (DkGpuAddr)(uintptr_t)b->cpu && s_images[k]->at < (DkGpuAddr)(uintptr_t)b->cpu + b->size)
		{
			CHECK(s_images[k]->frontend < 0, "the memory of the frame the frontend has let go of");
			glDeleteTextures(1, &s_images[k]->tex);
			free(s_images[k]);
			s_images[k] = NULL;
		}
	for (i = 0; i < MAX_BLOCKS; i++)
		if (s_block[i] == b)
			s_block[i] = NULL;
	s_blocks--;
	free(b);
}

/* --- the frontend --------------------------------------------------------- */

#define INDICES 3
static struct retro_hw_render_interface_deko3d s_iface;
static unsigned s_index;
static struct { uint32_t id; unsigned w, h, x, y; } s_shown[INDICES], s_frame;

static void fe_let_go(unsigned i)
{
	if (s_shown[i].id && s_images[s_shown[i].id] && s_images[s_shown[i].id]->frontend == (int)i)
		s_images[s_shown[i].id]->frontend = -1;
	s_shown[i].id = 0;
}
static uint32_t fe_get_index(void* h) { (void)h; return s_index; }
static uint32_t fe_get_mask(void* h) { (void)h; return (1u << INDICES) - 1; }
static void fe_wait(void* h) { (void)h; fe_let_go(s_index); }
static void fe_set_image(void* h, const struct retro_deko3d_image* im, const DkFence* acquire)
{
	const dk_image_t* l;
	const fence_t* f = (const fence_t*)acquire;
	(void)h;
	fe_let_go(s_index);
	s_frame.id = 0;
	if (!im)
		return;
	l = (const dk_image_t*)im->image;
	CHECK(l->flags & DkImageFlags_Usage2DEngine, "the frontend is given an image it cannot copy from");
	CHECK(l->format == DkImageFormat_RGBA8_Unorm, "the frontend is given an image of format %d", (int)l->format);
	CHECK(im->image_width == l->w && im->image_height == l->h, "the frontend's image is %ux%u, said to be %ux%u", l->w, l->h,
		im->image_width, im->image_height);
	CHECK(im->x + im->width <= l->w && im->y + im->height <= l->h && im->width && im->height, "the frontend's rectangle");
	CHECK(f && f->valid && f->flush, "the frontend's fence was not signalled");
	CHECK(!f || f->serial <= s_flushed, "the queue was not flushed before the frontend was given its image");
	CHECK(s_images[l->id], "the frontend is given an image that is gone");
	s_shown[s_index].id = l->id;
	s_shown[s_index].w  = im->width;
	s_shown[s_index].h  = im->height;
	s_shown[s_index].x  = im->x;
	s_shown[s_index].y  = im->y;
	s_frame             = s_shown[s_index];
	if (s_images[l->id])
		s_images[l->id]->frontend = (int)s_index;
	s_index = (s_index + 1) % INDICES;
}

struct retro_hw_render_interface_deko3d* dkgl_interface(void) { return &s_iface; }
void dkgl_frontend_idle(void)
{
	unsigned i;
	for (i = 0; i < INDICES; i++)
		fe_let_go(i);
	s_frame.id = 0;
}

int dkgl_read_frame(unsigned* w, unsigned* h, unsigned char** rows)
{
	const image_t* im = s_frame.id ? s_images[s_frame.id] : NULL;
	if (!im)
		return 0;
	*w    = s_frame.w;
	*h    = s_frame.h;
	*rows = (unsigned char*)malloc((size_t)*w * *h * 4);
	glFinish();
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glGetTextureSubImage(im->tex, 0, (GLint)s_frame.x, (GLint)s_frame.y, 0, (GLsizei)*w, (GLsizei)*h, 1, GL_RGBA, GL_UNSIGNED_BYTE,
		(GLsizei)(*w * *h * 4), *rows);
	return glGetError() == GL_NO_ERROR;
}

static void APIENTRY gl_says(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei n, const GLchar* text,
	const void* user)
{
	(void)source;
	(void)id;
	(void)severity;
	(void)n;
	(void)user;
	if (type == GL_DEBUG_TYPE_ERROR)
		printf("dkgl: GL: %s\n", text);
}

int dkgl_open(dkgl_proc_t (*get_proc)(const char*))
{
	static const GLenum target = GL_COLOR_ATTACHMENT0;
	int i;
	if (!gladLoadGLLoader((GLADloadproc)get_proc) || !GLAD_GL_VERSION_4_5)
		return 0;
	if (!gs_dk_bank_open(&s_bank))
	{
		FAIL("the bank does not unpack");
		return 0;
	}
	glGenFramebuffers(1, &s_fbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_fbo);
	glDrawBuffers(1, &target);
	glCreateFramebuffers(2, s_fbo2);
	glCreateVertexArrays(1, &s_vao);
	for (i = 0; i < 2; i++)
		glCreateBuffers(16, s_buf[i]);
	glCreateBuffers(1, &s_vbuf);
	glCreateBuffers(1, &s_ibuf);
	glCreateBuffers(1, &s_sbuf);
	if (getenv("DKGL_DEBUG"))
	{
		glEnable(GL_DEBUG_OUTPUT);
		glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
		glDebugMessageCallback(gl_says, NULL);
	}
	glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
	glEnable(GL_PROGRAM_POINT_SIZE);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DITHER);
	glDisable(GL_MULTISAMPLE);
	q.line = 1.0f;
	memset(&s_iface, 0, sizeof(s_iface));
	s_iface.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
	s_iface.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
	s_iface.handle              = &s_iface;
	s_iface.device              = (DkDevice)&s_device;
	s_iface.set_image           = fe_set_image;
	s_iface.get_sync_index      = fe_get_index;
	s_iface.get_sync_index_mask = fe_get_mask;
	s_iface.wait_sync_index     = fe_wait;
	return 1;
}

void dkgl_close(void)
{
	CHECK(s_blocks == 0, "%d memory blocks left behind", s_blocks);
	gs_dk_bank_close(&s_bank);
}
