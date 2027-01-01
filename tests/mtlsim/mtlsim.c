/* mtlsim.c: see mtlsim.h. */
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtlsim.h"

#if !defined(__x86_64__)
#error "mtlsim's objc_msgSend is written for x86-64"
#endif

typedef unsigned long nsuint;
typedef void (*imp_t)(void);

unsigned mtlsim_errors, mtlsim_waits, mtlsim_passes, mtlsim_draws, mtlsim_pipelines, mtlsim_pipelines_playing;
int mtlsim_apple = 1, mtlsim_fetch, mtlsim_barriers = 1, mtlsim_old, mtlsim_one_colour;
static __thread int playing;

void mtlsim_play(int on) { playing = on; }

void mtlsim_error(const char *fmt, ...)
{
   va_list ap;
   if (__sync_fetch_and_add(&mtlsim_errors, 1) >= 24)
      return;
   fputs("mtlsim: ", stderr);
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

/* --- the runtime -------------------------------------------------------- */

#define MAX_SELS 160

struct objc_selector { const char *name; };
static struct objc_selector sels[MAX_SELS];

/* (any thread's: a place in the list is whoever's name got there first) */
SEL sel_registerName(const char *name)
{
   unsigned i;
   char *copy = NULL;
   for (i = 0; i < MAX_SELS; i++)
   {
      const char *there = __atomic_load_n(&sels[i].name, __ATOMIC_ACQUIRE);
      if (!there)
      {
         if (!copy)
            copy = strdup(name);
         if (__atomic_compare_exchange_n(&sels[i].name, &there, (const char *)copy, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return &sels[i];
      }
      if (!strcmp(there, name))
      {
         free(copy);
         return &sels[i];
      }
   }
   fprintf(stderr, "mtlsim: too many selectors\n");
   abort();
}

enum
{
   K_CLASS, K_POOL, K_STRING, K_DATA, K_DEVICE, K_QUEUE, K_CMD, K_BLIT, K_RENDER,
   K_BUFFER, K_TEXTURE, K_LIBRARY, K_FUNCTION, K_PSO, K_DSS, K_SAMPLER,
   K_TEXDESC, K_PSODESC, K_STDESC, K_DSDESC, K_SAMPDESC, K_PASSDESC,
   K_PART,        /* an array or an attachment inside a descriptor: its owner's */
   K_COUNT
};
static const char *const kind_name[K_COUNT] =
{
   "class", "autorelease pool", "string", "data", "device", "command queue", "command buffer",
   "blit encoder", "render encoder", "buffer", "texture", "library", "function",
   "pipeline state", "depth state", "sampler state", "texture descriptor",
   "pipeline descriptor", "stencil descriptor", "depth descriptor", "sampler descriptor",
   "pass descriptor", "part of a descriptor"
};

typedef struct sim_class
{
   const char *name;
   imp_t imps[MAX_SELS];
} sim_class_t;

struct objc_object
{
   sim_class_t *isa;
   int kind, refs;         /* refs 0: dead */
   void (*dealloc)(id);
};

static unsigned alive;
unsigned mtlsim_alive(void) { return alive; }

static sim_class_t classes[K_COUNT];     /* instances', by kind */
static sim_class_t metas[8];             /* the classes' own */
static struct objc_object class_objs[8];
static const char *const class_names[8] =
{
   "NSAutoreleasePool", "NSString", "MTLTextureDescriptor", "MTLRenderPipelineDescriptor",
   "MTLStencilDescriptor", "MTLDepthStencilDescriptor", "MTLSamplerDescriptor",
   "MTLRenderPassDescriptor"
};
static void sim_setup(void);
static pthread_once_t set_up = PTHREAD_ONCE_INIT;

Class objc_getClass(const char *name)
{
   unsigned i;
   pthread_once(&set_up, sim_setup);
   for (i = 0; i < 8; i++)
      if (!strcmp(class_names[i], name))
         return &class_objs[i];
   return NULL;            /* as for MTLHeapDescriptor on an old system */
}

static void *nil_imp(void) { return NULL; }

/* what objc_msgSend jumps to */
imp_t mtlsim_lookup(id obj, SEL sel)
{
   imp_t imp;
   if (!obj)
      return (imp_t)nil_imp;
   if (!obj->refs)
   {
      mtlsim_error("%s sent to a %s that was released", sel->name, kind_name[obj->kind]);
      return (imp_t)nil_imp;
   }
   imp = obj->isa->imps[sel - sels];
   if (!imp)
   {
      mtlsim_error("a %s does not take %s", obj->isa->name, sel->name);
      return (imp_t)nil_imp;
   }
   return imp;
}

/* The arguments stay where the caller put them, in registers and on the
 * stack, and the method returns to the caller. */
__asm__(
   ".text\n"
   ".globl objc_msgSend\n"
   ".type objc_msgSend,@function\n"
   "objc_msgSend:\n"
   "  pushq %rbp\n"
   "  movq %rsp, %rbp\n"
   "  subq $176, %rsp\n"
   "  movq %rdi, 0(%rsp)\n"
   "  movq %rsi, 8(%rsp)\n"
   "  movq %rdx, 16(%rsp)\n"
   "  movq %rcx, 24(%rsp)\n"
   "  movq %r8, 32(%rsp)\n"
   "  movq %r9, 40(%rsp)\n"
   "  movdqu %xmm0, 48(%rsp)\n"
   "  movdqu %xmm1, 64(%rsp)\n"
   "  movdqu %xmm2, 80(%rsp)\n"
   "  movdqu %xmm3, 96(%rsp)\n"
   "  movdqu %xmm4, 112(%rsp)\n"
   "  movdqu %xmm5, 128(%rsp)\n"
   "  movdqu %xmm6, 144(%rsp)\n"
   "  movdqu %xmm7, 160(%rsp)\n"
   "  call mtlsim_lookup@PLT\n"
   "  movq 0(%rsp), %rdi\n"
   "  movq 8(%rsp), %rsi\n"
   "  movq 16(%rsp), %rdx\n"
   "  movq 24(%rsp), %rcx\n"
   "  movq 32(%rsp), %r8\n"
   "  movq 40(%rsp), %r9\n"
   "  movdqu 48(%rsp), %xmm0\n"
   "  movdqu 64(%rsp), %xmm1\n"
   "  movdqu 80(%rsp), %xmm2\n"
   "  movdqu 96(%rsp), %xmm3\n"
   "  movdqu 112(%rsp), %xmm4\n"
   "  movdqu 128(%rsp), %xmm5\n"
   "  movdqu 144(%rsp), %xmm6\n"
   "  movdqu 160(%rsp), %xmm7\n"
   "  movq %rbp, %rsp\n"
   "  popq %rbp\n"
   "  jmp *%rax\n"
   ".size objc_msgSend, .-objc_msgSend\n");

static void *obj_new(int kind, size_t size, void (*dealloc)(id))
{
   id o = (id)calloc(1, size);
   pthread_once(&set_up, sim_setup);
   o->isa     = &classes[kind];
   o->kind    = kind;
   o->refs    = 1;
   o->dealloc = dealloc;
   __sync_fetch_and_add(&alive, 1);
   return o;
}

static id m_retain(id o, SEL s)
{
   (void)s;
   if (o->kind != K_CLASS && o->kind != K_PART)
      __sync_fetch_and_add(&o->refs, 1);
   return o;
}

static void m_release(id o, SEL s)
{
   (void)s;
   if (o->kind == K_CLASS || o->kind == K_PART)
      return;
   if (__sync_sub_and_fetch(&o->refs, 1))
      return;
   if (o->dealloc)
      o->dealloc(o);
   __sync_fetch_and_sub(&alive, 1);       /* the memory stays, to tell a message to the dead */
}

static id keep(void *o) { return o ? m_retain((id)o, NULL) : NULL; }
static void drop(void *o) { if (o) m_release((id)o, NULL); }

static BOOL m_responds(id o, SEL s, SEL which)
{
   (void)s;
   return o->isa->imps[which - sels] != NULL;
}

/* the pools */
typedef struct { struct objc_object o; id *held; unsigned n, cap; } sim_pool_t;
static __thread sim_pool_t *pools[16];
static __thread unsigned num_pools;

static id autorelease(void *o)
{
   sim_pool_t *p;
   if (!num_pools)
   {
      mtlsim_error("a %s was handed out with no autorelease pool to hold it", kind_name[((id)o)->kind]);
      return (id)o;
   }
   p = pools[num_pools - 1];
   if (p->n == p->cap)
      p->held = (id *)realloc(p->held, sizeof(id) * (p->cap = p->cap * 2 + 16));
   p->held[p->n++] = (id)o;
   return (id)o;
}

static id pool_new(id cls, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)obj_new(K_POOL, sizeof(*p), NULL);
   (void)cls; (void)s;
   if (num_pools == 16)
      abort();
   pools[num_pools++] = p;
   return &p->o;
}

static void pool_drain(id o, SEL s)
{
   sim_pool_t *p = (sim_pool_t *)o;
   unsigned i;
   if (!num_pools || pools[num_pools - 1] != p)
   {
      mtlsim_error("an autorelease pool drained out of turn");
      return;
   }
   num_pools--;
   for (i = 0; i < p->n; i++)
      drop(p->held[i]);
   free(p->held);
   p->held = NULL;
   m_release(o, s);
}

typedef struct { struct objc_object o; char *text; } sim_string_t;
static void string_dealloc(id o) { free(((sim_string_t *)o)->text); }
static id string_make(const char *text)
{
   sim_string_t *st = (sim_string_t *)obj_new(K_STRING, sizeof(*st), string_dealloc);
   st->text = strdup(text);
   return autorelease(st);
}
static id string_with(id cls, SEL s, const char *text) { (void)cls; (void)s; return string_make(text); }
static const char *string_utf8(id o, SEL s) { (void)s; return ((sim_string_t *)o)->text; }
/* an error is its own description */
static id string_self(id o, SEL s) { (void)s; return o; }

/* (what a block is made of: paraLLEl-GS's, in the same core, which does
 * not draw here) */
extern void* _NSConcreteStackBlock[32];
void* _NSConcreteStackBlock[32];

typedef struct { struct objc_object o; unsigned char *bytes; size_t size; } sim_data_t;
static void data_dealloc(id o) { free(((sim_data_t *)o)->bytes); }
id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor)
{
   sim_data_t *d = (sim_data_t *)obj_new(K_DATA, sizeof(*d), data_dealloc);
   (void)queue; (void)destructor;
   d->bytes = (unsigned char *)malloc(size);
   memcpy(d->bytes, buffer, size);
   d->size = size;
   return &d->o;
}

/* --- Metal's objects ---------------------------------------------------- */

#define FMT_R8      10
#define FMT_R16UI   23
#define FMT_R32UI   53
#define FMT_RGBA8   70
#define FMT_RGBA16  110
#define FMT_D32S8   260
#define STORAGE_SHARED 0
#define STORAGE_PRIVATE 2
#define USAGE_READ 1
#define USAGE_TARGET 4
#define MAX_LEVELS 14
#define LOAD_DONT_CARE 0
#define LOAD_LOAD 1
#define LOAD_CLEAR 2

typedef struct { nsuint width, height, depth; } mtl_size_t;
typedef struct { nsuint x, y, z; } mtl_origin_t;
typedef struct { nsuint x, y, width, height; } mtl_rect_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

typedef struct { struct objc_object o; unsigned char *bytes; nsuint length; } sim_buffer_t;
typedef struct sim_texture
{
   struct objc_object o;
   unsigned w, h, format, usage, levels;
   void *level[MAX_LEVELS];       /* texels by format; depth: floats */
   unsigned char *stencil;
} sim_texture_t;
typedef struct { struct objc_object o; unsigned format, w, h, storage, usage, levels; } sim_texdesc_t;
typedef struct { struct objc_object o; const mtlsim_function_t *f; } sim_function_t;
typedef struct { struct objc_object o; unsigned index; } sim_library_t;
typedef struct { struct objc_object o; unsigned compare, pass; } sim_stdesc_t;
typedef struct
{
   struct objc_object o;
   unsigned compare, write;
   sim_stdesc_t *front, *back;                  /* a descriptor's */
   unsigned stencil, st_compare, st_pass;       /* a state's */
} sim_dss_t;
typedef struct { struct objc_object o; unsigned min, mag, mip, repeat_s, repeat_t, aniso; float max_lod; } sim_sampler_t;

typedef struct
{
   struct objc_object o;
   unsigned format, mask, blend, src_rgb, dst_rgb, src_a, dst_a, op_rgb, op_a;
} sim_color_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_color_t color;
   sim_function_t *vs, *fs;
   unsigned depth_format, stencil_format;
} sim_psodesc_t;
typedef struct
{
   struct objc_object o;
   const mtlsim_function_t *vs, *fs;
   sim_color_t color;
   unsigned depth_format;
   int link[16];           /* a fragment argument's place among the vertex results */
   int outs[3];            /* which result is the colour, the second, the depth */
   int fetches;
} sim_pso_t;
typedef struct
{
   struct objc_object o;
   sim_texture_t *tex;
   unsigned load, store, clear_stencil;
   mtl_color_t clear;
   double clear_depth;
} sim_att_t;
typedef struct
{
   struct objc_object o;
   struct objc_object colors;
   sim_att_t color, depth, stencil;
} sim_passdesc_t;

#define VS_BUFFERS 5
#define FS_BUFFERS 4
#define FS_TEXTURES 3
#define MAX_BYTES 512

/* what a draw is made with */
typedef struct
{
   sim_pso_t *pso;
   sim_dss_t *dss;
   mtl_viewport_t vp;
   mtl_rect_t scissor;
   int scissored;
   sim_buffer_t *vbuf[VS_BUFFERS];
   nsuint voff[VS_BUFFERS];
   unsigned vlen[VS_BUFFERS], flen[FS_BUFFERS];  /* of bytes set, which are in the state itself */
   __attribute__((aligned(16))) unsigned char vbytes[VS_BUFFERS][MAX_BYTES], fbytes[FS_BUFFERS][MAX_BYTES];
   sim_texture_t *ftex[FS_TEXTURES];
   sim_sampler_t *fsamp[FS_TEXTURES];
   float constant[4];
   unsigned ref;
} sim_state_t;

enum { OP_PASS, OP_DRAW, OP_BUF_TEX, OP_TEX_TEX, OP_TEX_BUF, OP_MIPS };
typedef struct
{
   int kind;
   sim_state_t *st;
   sim_texture_t *color, *depth;
   unsigned color_load, depth_load, stencil_load, stencil_store, clear_stencil;
   mtl_color_t clear;
   double clear_depth;
   unsigned prim;
   nsuint count, ioff;
   sim_buffer_t *sbuf, *dbuf;
   sim_texture_t *stex, *dtex;
   nsuint soff, doff, pitch;
   unsigned x, y, w, h, sx, sy, slevel, dlevel;
} sim_op_t;

struct sim_queue;
typedef struct sim_cmd
{
   struct objc_object o;
   struct sim_queue *queue;
   sim_op_t *ops;
   unsigned num_ops, cap_ops;
   id *held;
   unsigned num_held, cap_held;
   int encoding, status;   /* 0 not committed, 2 committed, 4 completed */
} sim_cmd_t;
typedef struct sim_queue
{
   struct objc_object o;
   sim_cmd_t **pending;
   unsigned num_pending, cap_pending, open;
} sim_queue_t;
typedef struct
{
   struct objc_object o;
   sim_cmd_t *cmd;
   int ended;
   /* a render encoder's */
   sim_texture_t *color, *depth;
   sim_state_t st;
   int dirty;              /* drawn since the last texture barrier */
   int changed;            /* the state since the last draw */
   sim_state_t *last;
} sim_encoder_t;

/* --- buffers and textures ---------------------------------------------- */

static void buffer_dealloc(id o) { free(((sim_buffer_t *)o)->bytes); ((sim_buffer_t *)o)->bytes = NULL; }
static id device_new_buffer(id dev, SEL s, nsuint length, nsuint options)
{
   sim_buffer_t *b;
   (void)dev; (void)s;
   if (!length || ((options >> 4) & 15) != STORAGE_SHARED)
   {
      mtlsim_error("a buffer of no length, or not shared");
      return NULL;
   }
   b = (sim_buffer_t *)obj_new(K_BUFFER, sizeof(*b), buffer_dealloc);
   b->length = length;
   /* (whole pages, as Metal has them) */
   if (posix_memalign((void **)&b->bytes, 4096, length))
      abort();
   memset(b->bytes, 0, length);
   return &b->o;
}
static void *buffer_contents(id o, SEL s) { (void)s; return ((sim_buffer_t *)o)->bytes; }

/* bytes a texel, or a block of a compressed format, and what a block spans */
static unsigned texel_size(unsigned format)
{
   switch (format)
   {
      case FMT_R8: return 1;
      case FMT_R16UI: return 2;
      case FMT_RGBA16: return 8;
      case 130: return 8;
      case 132: case 134: case 152: return 16;
      default: break;
   }
   return 4;
}
static unsigned block_side(unsigned format) { return format >= 130 && format <= 152 ? 4 : 1; }
static unsigned level_side(unsigned size, unsigned level) { return size >> level ? size >> level : 1; }
static unsigned level_blocks(const sim_texture_t *t, unsigned side, unsigned level)
{
   const unsigned b = block_side(t->format);
   return (level_side(side, level) + b - 1) / b;
}

static void texture_dealloc(id o)
{
   sim_texture_t *t = (sim_texture_t *)o;
   unsigned i;
   for (i = 0; i < MAX_LEVELS; i++)
   {
      free(t->level[i]);
      t->level[i] = NULL;
   }
   free(t->stencil);
   t->stencil = NULL;
}
static id texdesc_new(id cls, SEL s)
{
   sim_texdesc_t *d = (sim_texdesc_t *)obj_new(K_TEXDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->format  = FMT_RGBA8;
   d->storage = 1;         /* managed, as on a Mac */
   d->usage   = USAGE_READ;
   d->levels  = 1;
   return &d->o;
}
#define SETTER(fn, type, field) \
   static void fn(id o, SEL s, nsuint v) { (void)s; ((type *)o)->field = (unsigned)v; }
SETTER(texdesc_format, sim_texdesc_t, format)
SETTER(texdesc_width, sim_texdesc_t, w)
SETTER(texdesc_height, sim_texdesc_t, h)
SETTER(texdesc_storage, sim_texdesc_t, storage)
SETTER(texdesc_usage, sim_texdesc_t, usage)
SETTER(texdesc_levels, sim_texdesc_t, levels)

static int is_depth(const sim_texture_t *t) { return t->format == FMT_D32S8; }

static id device_new_texture(id dev, SEL s, id desc)
{
   sim_texdesc_t *d = (sim_texdesc_t *)desc;
   sim_texture_t *t;
   unsigned i;
   (void)dev; (void)s;
   if (!d || !d->w || !d->h || d->w > 16384 || d->h > 16384)
   {
      mtlsim_error("a texture of %ux%u", d ? d->w : 0, d ? d->h : 0);
      return NULL;
   }
   switch (d->format)
   {
      case FMT_R8: case FMT_R16UI: case FMT_R32UI: case FMT_RGBA8: case FMT_RGBA16: case FMT_D32S8:
         break;
      case 130: case 132: case 134: case 152:
         if (!(d->usage & USAGE_TARGET))
            break;
         /* fall through */
      default:
         mtlsim_error("pixel format %u with usage %u is not one mtlsim has", d->format, d->usage);
         return NULL;
   }
   if (d->storage != STORAGE_PRIVATE)
   {
      mtlsim_error("a texture that is not the GPU's alone (storage mode %u)", d->storage);
      return NULL;
   }
   if (!d->levels || d->levels > MAX_LEVELS || (d->levels > 1 && !((d->w | d->h) >> (d->levels - 1))))
   {
      mtlsim_error("%u levels of a %ux%u texture", d->levels, d->w, d->h);
      return NULL;
   }
   t = (sim_texture_t *)obj_new(K_TEXTURE, sizeof(*t), texture_dealloc);
   t->w = d->w; t->h = d->h; t->format = d->format; t->usage = d->usage; t->levels = d->levels;
   for (i = 0; i < t->levels; i++)
   {
      /* what is in it before it is written is anything */
      size_t size = (size_t)level_blocks(t, t->w, i) * level_blocks(t, t->h, i) * texel_size(t->format);
      t->level[i] = malloc(size);
      memset(t->level[i], 0xA7, size);
   }
   if (is_depth(t))
   {
      t->stencil = (unsigned char *)malloc((size_t)t->w * t->h);
      memset(t->stencil, 0xA7, (size_t)t->w * t->h);
   }
   return &t->o;
}

/* A texel as a function reads it: of an integer format, its bits */
static void texel_get(const sim_texture_t *t, unsigned level, unsigned x, unsigned y, float *c)
{
   const size_t at = (size_t)y * level_side(t->w, level) + x;
   const void *px  = t->level[level];
   int i;
   c[1] = c[2] = 0.0f; c[3] = 1.0f;
   switch (t->format)
   {
      case FMT_RGBA8:
         for (i = 0; i < 4; i++)
            c[i] = ((const unsigned char *)px)[at * 4 + (unsigned)i] / 255.0f;
         break;
      case FMT_RGBA16:
         for (i = 0; i < 4; i++)
            c[i] = ((const unsigned short *)px)[at * 4 + (unsigned)i] / 65535.0f;
         break;
      case FMT_R8:
         c[0] = ((const unsigned char *)px)[at] / 255.0f;
         break;
      case FMT_D32S8:
         c[0] = ((const float *)px)[at];
         break;
      default:
         mtlsim_error("a read of a texture of format %u", t->format);
         c[0] = 0.0f;
         break;
   }
}

static float unit(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }   /* a NaN is 0 */

static void texel_put(sim_texture_t *t, unsigned x, unsigned y, const float *c, unsigned mask)
{
   const size_t at = (size_t)y * t->w + x;
   unsigned i;
   switch (t->format)
   {
      case FMT_RGBA8:
         for (i = 0; i < 4; i++)
            if (mask >> (3 - i) & 1)
               ((unsigned char *)t->level[0])[at * 4 + i] = (unsigned char)lrintf(unit(c[i]) * 255.0f);
         break;
      case FMT_RGBA16:
         for (i = 0; i < 4; i++)
            if (mask >> (3 - i) & 1)
               ((unsigned short *)t->level[0])[at * 4 + i] = (unsigned short)lrintf(unit(c[i]) * 65535.0f);
         break;
      case FMT_R8:
         if (mask & 8)
            ((unsigned char *)t->level[0])[at] = (unsigned char)lrintf(unit(c[0]) * 255.0f);
         break;
      case FMT_R16UI:
      {
         unsigned v;
         memcpy(&v, c, 4);
         if (mask & 8)
            ((unsigned short *)t->level[0])[at] = (unsigned short)v;
         break;
      }
      case FMT_R32UI:
         if (mask & 8)
            memcpy((unsigned *)t->level[0] + at, c, 4);
         break;
      default:
         break;
   }
}

int mtlsim_texture_read(id texture, unsigned *w, unsigned *h, unsigned char **rgba)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (!t || t->o.kind != K_TEXTURE || !t->o.refs || t->format != FMT_RGBA8)
      return 0;
   *w = t->w; *h = t->h;
   *rgba = (unsigned char *)malloc((size_t)t->w * t->h * 4);
   memcpy(*rgba, t->level[0], (size_t)t->w * t->h * 4);
   return 1;
}
int mtlsim_shown_ok(id texture)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (!t || t->o.kind != K_TEXTURE || !t->o.refs)
      mtlsim_error("the frame handed over is no texture");
   else if (t->format != FMT_RGBA8 || t->levels != 1 || !(t->usage & USAGE_READ))
      mtlsim_error("the frame handed over is not one a frontend can draw from");
   else
      return 1;
   return 0;
}

/* --- shaders ------------------------------------------------------------ */

static id device_new_library(id dev, SEL s, id data, id *error)
{
   sim_data_t *d = (sim_data_t *)data;
   unsigned hash = 2166136261u, i;
   sim_library_t *l;
   size_t n;
   (void)dev; (void)s;
   /* (a function's tag: its name, its length, and the version of the AIR) */
   for (n = 0; mtlsim_old && d && n + 8 < d->size; n++)
      if (!memcmp(d->bytes + n, "VERS\10\0", 6) && d->bytes[n + 6] >= 2)
      {
         if (error)
            *error = string_make("AIR of a later system");
         return NULL;
      }
   for (n = 0; d && n < d->size; n++)
      hash = (hash ^ d->bytes[n]) * 16777619u;
   for (i = 0; d && i < mtlsim_num_libraries; i++)
      if (d->size == mtlsim_libraries[i].size && hash == mtlsim_libraries[i].hash)
         break;
   if (!d || i == mtlsim_num_libraries)
   {
      mtlsim_error("a library that is not one the core was built with");
      if (error)
         *error = string_make("not a library mtlsim was built with");
      return NULL;
   }
   l = (sim_library_t *)obj_new(K_LIBRARY, sizeof(*l), NULL);
   l->index = i;
   return &l->o;
}

static id library_new_function(id o, SEL s, id name)
{
   const char *want = name ? ((sim_string_t *)name)->text : "";
   unsigned i;
   (void)s;
   for (i = 0; i < mtlsim_num_functions; i++)
      if (mtlsim_functions[i].library == ((sim_library_t *)o)->index && !strcmp(mtlsim_functions[i].name, want))
      {
         sim_function_t *f = (sim_function_t *)obj_new(K_FUNCTION, sizeof(*f), NULL);
         f->f = &mtlsim_functions[i];
         return &f->o;
      }
   return NULL;
}

/* --- descriptors -------------------------------------------------------- */

static void part_init(struct objc_object *o, sim_class_t *cls)
{
   o->isa  = cls;
   o->kind = K_PART;
   o->refs = 1;
}

static sim_class_t cls_color_array, cls_color, cls_pass_array, cls_att;

static void psodesc_dealloc(id o)
{
   sim_psodesc_t *d = (sim_psodesc_t *)o;
   drop(d->vs); drop(d->fs);
}
static id psodesc_new(id cls, SEL s)
{
   sim_psodesc_t *d = (sim_psodesc_t *)obj_new(K_PSODESC, sizeof(*d), psodesc_dealloc);
   (void)cls; (void)s;
   part_init(&d->colors, &cls_color_array);
   part_init(&d->color.o, &cls_color);
   d->color.mask = 15;
   d->color.src_rgb = d->color.src_a = 1;
   return &d->o;
}
#define OWNER(type, member, part) ((type *)((char *)(part) - offsetof(type, member)))
static id psodesc_colors(id o, SEL s) { (void)s; return &((sim_psodesc_t *)o)->colors; }
static id color_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i ? NULL : &OWNER(sim_psodesc_t, colors, o)->color.o;
}
#define OBJ_SETTER(fn, type, field, ftype) \
   static void fn(id o, SEL s, id v) \
   { ftype **f = &((type *)o)->field; (void)s; keep(v); drop(*f); *f = (ftype *)v; }
OBJ_SETTER(psodesc_vs, sim_psodesc_t, vs, sim_function_t)
OBJ_SETTER(psodesc_fs, sim_psodesc_t, fs, sim_function_t)
SETTER(psodesc_depth, sim_psodesc_t, depth_format)
SETTER(psodesc_stencil, sim_psodesc_t, stencil_format)
SETTER(color_format, sim_color_t, format)
SETTER(color_mask, sim_color_t, mask)
SETTER(color_src_rgb, sim_color_t, src_rgb)
SETTER(color_dst_rgb, sim_color_t, dst_rgb)
SETTER(color_src_a, sim_color_t, src_a)
SETTER(color_dst_a, sim_color_t, dst_a)
SETTER(color_op_rgb, sim_color_t, op_rgb)
SETTER(color_op_a, sim_color_t, op_a)
static void color_blend(id o, SEL s, BOOL v) { (void)s; ((sim_color_t *)o)->blend = v != 0; }

static id stdesc_new(id cls, SEL s)
{
   sim_stdesc_t *d = (sim_stdesc_t *)obj_new(K_STDESC, sizeof(*d), NULL);
   (void)cls; (void)s;
   d->compare = 7;
   return &d->o;
}
SETTER(stdesc_compare, sim_stdesc_t, compare)
SETTER(stdesc_pass, sim_stdesc_t, pass)
static void dsdesc_dealloc(id o) { drop(((sim_dss_t *)o)->front); drop(((sim_dss_t *)o)->back); }
static id dsdesc_new(id cls, SEL s)
{
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSDESC, sizeof(*d), dsdesc_dealloc);
   (void)cls; (void)s;
   d->compare = 7;
   return &d->o;
}
SETTER(dsdesc_compare, sim_dss_t, compare)
OBJ_SETTER(dsdesc_front, sim_dss_t, front, sim_stdesc_t)
OBJ_SETTER(dsdesc_back, sim_dss_t, back, sim_stdesc_t)
static void dsdesc_write(id o, SEL s, BOOL v) { (void)s; ((sim_dss_t *)o)->write = v != 0; }
static id device_new_dss(id dev, SEL s, id desc)
{
   const sim_dss_t *from = (const sim_dss_t *)desc;
   sim_dss_t *d = (sim_dss_t *)obj_new(K_DSS, sizeof(*d), NULL);
   (void)dev; (void)s;
   d->compare = from->compare;
   d->write   = from->write;
   if ((from->front != NULL) != (from->back != NULL))
      mtlsim_error("a stencil test of one face alone");
   if (from->front)
   {
      d->stencil    = 1;
      d->st_compare = from->front->compare;
      d->st_pass    = from->front->pass;
   }
   return &d->o;
}

static id sampdesc_new(id cls, SEL s)
{
   sim_sampler_t *d = (sim_sampler_t *)obj_new(K_SAMPDESC, sizeof(sim_sampler_t), NULL);
   (void)cls; (void)s;
   d->aniso   = 1;
   d->max_lod = 3.4e38f;
   return &d->o;
}
SETTER(sampdesc_min, sim_sampler_t, min)
SETTER(sampdesc_mag, sim_sampler_t, mag)
SETTER(sampdesc_mip, sim_sampler_t, mip)
SETTER(sampdesc_aniso, sim_sampler_t, aniso)
static void sampdesc_s(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->repeat_s = v == 2; }
static void sampdesc_t(id o, SEL s, nsuint v) { (void)s; ((sim_sampler_t *)o)->repeat_t = v == 2; }
static void sampdesc_lod(id o, SEL s, float v) { (void)s; ((sim_sampler_t *)o)->max_lod = v; }
static id device_new_sampler(id dev, SEL s, id desc)
{
   sim_sampler_t *d = (sim_sampler_t *)obj_new(K_SAMPLER, sizeof(*d), NULL);
   const struct objc_object own = d->o;
   (void)dev; (void)s;
   memcpy(d, desc, sizeof(*d));
   d->o = own;
   if (!d->aniso || d->aniso > 16)
      mtlsim_error("a sampler of anisotropy %u", d->aniso);
   return &d->o;
}

static void passdesc_dealloc(id o)
{
   sim_passdesc_t *d = (sim_passdesc_t *)o;
   drop(d->color.tex); drop(d->depth.tex); drop(d->stencil.tex);
}
static id passdesc_make(id cls, SEL s)
{
   sim_passdesc_t *d = (sim_passdesc_t *)obj_new(K_PASSDESC, sizeof(*d), passdesc_dealloc);
   (void)cls; (void)s;
   part_init(&d->colors, &cls_pass_array);
   part_init(&d->color.o, &cls_att);
   part_init(&d->depth.o, &cls_att);
   part_init(&d->stencil.o, &cls_att);
   d->color.store = 1;
   d->depth.load = d->stencil.load = LOAD_CLEAR;
   d->depth.clear_depth = 1.0;
   return autorelease(d);
}
static id passdesc_colors(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->colors; }
static id passdesc_depth(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->depth.o; }
static id passdesc_stencil(id o, SEL s) { (void)s; return &((sim_passdesc_t *)o)->stencil.o; }
static id pass_array_at(id o, SEL s, nsuint i)
{
   (void)s;
   return i ? NULL : &OWNER(sim_passdesc_t, colors, o)->color.o;
}
OBJ_SETTER(att_texture, sim_att_t, tex, sim_texture_t)
SETTER(att_load, sim_att_t, load)
SETTER(att_store, sim_att_t, store)
static void att_clear(id o, SEL s, mtl_color_t c) { (void)s; ((sim_att_t *)o)->clear = c; }
static void att_clear_depth(id o, SEL s, double d) { (void)s; ((sim_att_t *)o)->clear_depth = d; }
static void att_clear_stencil(id o, SEL s, unsigned v) { (void)s; ((sim_att_t *)o)->clear_stencil = v; }

/* --- pipeline states ---------------------------------------------------- */

static int color_drawable(unsigned format)
{
   return format == FMT_RGBA8 || format == FMT_RGBA16 || format == FMT_R8 || format == FMT_R16UI || format == FMT_R32UI;
}

static int dual_factor(unsigned f) { return f >= 15 && f <= 18; }

static id device_new_pso(id dev, SEL s, id desc, id *error)
{
   sim_psodesc_t *d = (sim_psodesc_t *)desc;
   sim_pso_t *p;
   const mtlsim_function_t *vs = d->vs ? d->vs->f : NULL, *fs = d->fs ? d->fs->f : NULL;
   const sim_color_t *c = &d->color;
   char why[200];
   unsigned i, j;
   int link[16], outs[3] = { -1, -1, -1 }, fetches = 0;
   (void)dev; (void)s;
   why[0] = 0;
   if (!vs || vs->fragment || !fs || !fs->fragment)
      snprintf(why, sizeof(why), "a pipeline state needs a vertex and a fragment function");
   else if (c->format && !color_drawable(c->format))
      snprintf(why, sizeof(why), "colour format %u cannot be drawn into", c->format);
   else if (d->depth_format != d->stencil_format || (d->depth_format && d->depth_format != FMT_D32S8))
      snprintf(why, sizeof(why), "depth format %u with stencil format %u", d->depth_format, d->stencil_format);
   else if (!c->format && !d->depth_format)
      snprintf(why, sizeof(why), "a pipeline state with nothing to draw into");
   else if (mtlsim_one_colour && fs->num_outs > 1 && fs->outs[1].kind == MTLSIM_TARGET && fs->outs[1].index)
      snprintf(why, sizeof(why), "%s has a second colour, which this GPU does not blend by", fs->name);
   for (i = 0; !why[0] && i < fs->num_args; i++)
   {
      const mtlsim_arg_t *a = &fs->args[i];
      link[i] = -1;
      if (a->kind == MTLSIM_TARGET)
      {
         fetches = 1;
         if (!mtlsim_apple || mtlsim_fetch == 1)
            snprintf(why, sizeof(why), "%s reads the colour attachment, which this GPU does not have it do", fs->name);
         continue;
      }
      if (a->kind != MTLSIM_VARYING)
         continue;
      for (j = 0; j < vs->num_outs; j++)
         if (vs->outs[j].kind == MTLSIM_VARYING && !strcmp(vs->outs[j].name, a->name)
               && vs->outs[j].comps == a->comps && !((vs->outs[j].flags ^ a->flags) & MTLSIM_INTEGER))
            link[i] = (int)j;
      if (link[i] < 0)
         snprintf(why, sizeof(why), "%s reads %s, which %s does not write", fs->name, a->name, vs->name);
   }
   for (i = 0; !why[0] && i < fs->num_outs; i++)
   {
      const mtlsim_arg_t *a = &fs->outs[i];
      const int whole = c->format == FMT_R16UI || c->format == FMT_R32UI;
      if (a->kind == MTLSIM_DEPTH)
         outs[2] = (int)i;
      else
      {
         outs[a->index] = (int)i;
         if (c->format && c->mask && !(a->flags & MTLSIM_INTEGER) != !whole)
            snprintf(why, sizeof(why), "%s gives %s for colour format %u", fs->name,
                  a->flags & MTLSIM_INTEGER ? "integers" : "floats", c->format);
      }
   }
   if (!why[0] && c->format && c->mask && outs[0] < 0)
      snprintf(why, sizeof(why), "%s gives no colour, and one is written", fs->name);
   if (!why[0] && outs[2] >= 0 && !d->depth_format)
      snprintf(why, sizeof(why), "%s gives a depth, and there is no depth attachment", fs->name);
   if (!why[0] && c->blend)
   {
      if ((dual_factor(c->src_rgb) || dual_factor(c->dst_rgb) || dual_factor(c->src_a) || dual_factor(c->dst_a)) && outs[1] < 0)
         snprintf(why, sizeof(why), "a blend by a second colour that %s does not have", fs->name);
      else if (c->format != FMT_RGBA8 && c->format != FMT_RGBA16)
         snprintf(why, sizeof(why), "a blend into colour format %u", c->format);
      else if (fetches)
         snprintf(why, sizeof(why), "%s reads the attachment, and the renderer has it blend for itself", fs->name);
   }
   if (why[0])
   {
      if (error)
         *error = string_make(why);
      return NULL;
   }
   p = (sim_pso_t *)obj_new(K_PSO, sizeof(*p), NULL);
   p->vs = vs;
   p->fs = fs;
   p->color = d->color;
   p->depth_format = d->depth_format;
   p->fetches = fetches;
   memcpy(p->link, link, sizeof(link));
   memcpy(p->outs, outs, sizeof(outs));
   __sync_fetch_and_add(&mtlsim_pipelines, 1);
   if (playing)
      __sync_fetch_and_add(&mtlsim_pipelines_playing, 1);
   return &p->o;
}

/* --- command buffers ---------------------------------------------------- */

static void cmd_hold(sim_cmd_t *c, void *o)
{
   if (!o)
      return;
   if (c->num_held == c->cap_held)
      c->held = (id *)realloc(c->held, sizeof(id) * (c->cap_held = c->cap_held * 2 + 64));
   c->held[c->num_held++] = keep(o);
}

static sim_op_t *cmd_op(sim_cmd_t *c, int kind)
{
   sim_op_t *op;
   if (c->num_ops == c->cap_ops)
      c->ops = (sim_op_t *)realloc(c->ops, sizeof(sim_op_t) * (c->cap_ops = c->cap_ops * 2 + 64));
   op = &c->ops[c->num_ops++];
   memset(op, 0, sizeof(*op));
   op->kind = kind;
   return op;
}

static void cmd_done(sim_cmd_t *c)
{
   unsigned i;
   const sim_state_t *freed = NULL;
   for (i = 0; i < c->num_ops; i++)
      if (c->ops[i].st && c->ops[i].st != freed)
      {
         freed = c->ops[i].st;   /* (draws with one state follow each other) */
         free(c->ops[i].st);
      }
   for (i = 0; i < c->num_held; i++)
      drop(c->held[i]);
   free(c->held); free(c->ops);
   c->held = NULL; c->ops = NULL;
   c->num_held = c->num_ops = c->cap_held = c->cap_ops = 0;
}
static void cmd_dealloc(id o)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   if (!c->status)
      c->queue->open--;
   cmd_done(c);
}

static id queue_command_buffer(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)obj_new(K_CMD, sizeof(*c), cmd_dealloc);
   sim_queue_t *q = (sim_queue_t *)o;
   (void)s;
   c->queue = q;
   if (++q->open + q->num_pending > 64)
      mtlsim_error("more than 64 command buffers not completed: Metal would wait here for ever");
   return autorelease(c);
}
static id device_new_queue(id dev, SEL s)
{
   (void)dev; (void)s;
   return (id)obj_new(K_QUEUE, sizeof(sim_queue_t), NULL);
}

static sim_cmd_t *enc_begin(id cmd, const char *what)
{
   sim_cmd_t *c = (sim_cmd_t *)cmd;
   if (c->status)
      mtlsim_error("%s on a command buffer that was committed", what);
   if (c->encoding)
      mtlsim_error("%s while another encoder of the command buffer is open", what);
   c->encoding = 1;
   return c;
}
static int enc_open(sim_encoder_t *e, const char *what)
{
   if (e->ended)
      mtlsim_error("%s on an encoder that has ended", what);
   return !e->ended;
}
static void enc_end(id o, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   (void)s;
   if (enc_open(e, "endEncoding"))
      e->cmd->encoding = 0;
   e->ended = 1;
}
static void enc_dealloc(id o)
{
   if (!((sim_encoder_t *)o)->ended)
      mtlsim_error("an encoder let go of before endEncoding");
}

static id cmd_blit(id cmd, SEL s)
{
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_BLIT, sizeof(*e), enc_dealloc);
   (void)s;
   e->cmd = enc_begin(cmd, "blitCommandEncoder");
   return autorelease(e);
}

static int inside(const sim_texture_t *t, nsuint level, mtl_origin_t at, mtl_size_t size)
{
   return level < t->levels && !at.z && size.depth == 1 && size.width && size.height
      && at.x + size.width <= level_side(t->w, (unsigned)level) && at.y + size.height <= level_side(t->h, (unsigned)level);
}

static void blit_buf_tex(id o, SEL s, id src, nsuint soff, nsuint pitch, nsuint image,
      mtl_size_t size, id dst, nsuint slice, nsuint level, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *b = (sim_buffer_t *)src;
   sim_texture_t *t = (sim_texture_t *)dst;
   sim_op_t *op;
   nsuint row, rows;
   unsigned block;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!b || !t || slice || is_depth(t) || !inside(t, level, at, size))
   {
      mtlsim_error("a copy to a texture outside it: %lux%lu at %lu,%lu, level %lu of %ux%u", size.width,
            size.height, at.x, at.y, level, t ? t->w : 0, t ? t->h : 0);
      return;
   }
   block = block_side(t->format);
   row   = (size.width + block - 1) / block * texel_size(t->format);
   rows  = (size.height + block - 1) / block;
   if (at.x % block || at.y % block || pitch < row || pitch % texel_size(t->format) || soff % texel_size(t->format)
         || soff % 4 || image < pitch * rows || soff + pitch * (rows - 1) + row > b->length)
   {
      mtlsim_error("a copy to a texture from outside its buffer, or at an offset or a pitch that does not fit");
      return;
   }
   op = cmd_op(e->cmd, OP_BUF_TEX);
   op->sbuf = b; op->dtex = t; op->soff = soff; op->pitch = pitch; op->dlevel = (unsigned)level;
   op->x = (unsigned)at.x / block; op->y = (unsigned)at.y / block; op->w = (unsigned)row; op->h = (unsigned)rows;
   cmd_hold(e->cmd, b); cmd_hold(e->cmd, t);
}

static void blit_tex_tex(id o, SEL s, id src, nsuint sslice, nsuint slevel, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint dslice, nsuint dlevel, mtl_origin_t at)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *a = (sim_texture_t *)src, *b = (sim_texture_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!a || !b || a->format != b->format)
   {
      mtlsim_error("a copy between textures of formats %u and %u", a ? a->format : 0, b ? b->format : 0);
      return;
   }
   if (sslice || dslice || !inside(a, slevel, from, size) || !inside(b, dlevel, at, size)
         || (a == b && from.x < at.x + size.width && at.x < from.x + size.width && from.y < at.y + size.height
            && at.y < from.y + size.height))
   {
      mtlsim_error("a copy between textures outside them, or onto itself: %lux%lu from %lu,%lu of %ux%u to %lu,%lu of %ux%u",
            size.width, size.height, from.x, from.y, a->w, a->h, at.x, at.y, b->w, b->h);
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_TEX);
   op->stex = a; op->dtex = b; op->slevel = (unsigned)slevel; op->dlevel = (unsigned)dlevel;
   op->sx = (unsigned)from.x; op->sy = (unsigned)from.y;
   op->x = (unsigned)at.x; op->y = (unsigned)at.y; op->w = (unsigned)size.width; op->h = (unsigned)size.height;
   cmd_hold(e->cmd, a); cmd_hold(e->cmd, b);
}

static void blit_tex_buf(id o, SEL s, id src, nsuint slice, nsuint level, mtl_origin_t from,
      mtl_size_t size, id dst, nsuint doff, nsuint pitch, nsuint image)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *t = (sim_texture_t *)src;
   sim_buffer_t *b = (sim_buffer_t *)dst;
   sim_op_t *op;
   (void)s;
   if (!enc_open(e, "a copy"))
      return;
   if (!t || !b || slice || is_depth(t) || !inside(t, level, from, size) || pitch % texel_size(t->format) || doff % 4
         || pitch < size.width * texel_size(t->format) || image < pitch * size.height
         || doff + pitch * (size.height - 1) + size.width * texel_size(t->format) > b->length)
   {
      mtlsim_error("a copy from a texture outside it or its buffer");
      return;
   }
   op = cmd_op(e->cmd, OP_TEX_BUF);
   op->stex = t; op->dbuf = b; op->doff = doff; op->pitch = pitch; op->slevel = (unsigned)level;
   op->sx = (unsigned)from.x; op->sy = (unsigned)from.y; op->w = (unsigned)size.width; op->h = (unsigned)size.height;
   cmd_hold(e->cmd, t); cmd_hold(e->cmd, b);
}

static void blit_mips(id o, SEL s, id tex)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_texture_t *t = (sim_texture_t *)tex;
   (void)s;
   if (!enc_open(e, "generateMipmapsForTexture:"))
      return;
   if (!t || t->levels < 2 || t->format != FMT_RGBA8)
   {
      mtlsim_error("the levels made of a texture that has one, or cannot be drawn into and filtered");
      return;
   }
   cmd_op(e->cmd, OP_MIPS)->dtex = t;
   cmd_hold(e->cmd, t);
}

/* --- the render encoder ------------------------------------------------- */

static const sim_texture_t *target_of(const sim_encoder_t *e) { return e->color ? e->color : e->depth; }

static id cmd_render(id cmd, SEL s, id desc)
{
   sim_passdesc_t *d = (sim_passdesc_t *)desc;
   sim_encoder_t *e = (sim_encoder_t *)obj_new(K_RENDER, sizeof(*e), enc_dealloc);
   const sim_texture_t *c, *z;
   sim_op_t *op;
   (void)s;
   e->cmd = enc_begin(cmd, "renderCommandEncoderWithDescriptor:");
   autorelease(e);
   c = d ? d->color.tex : NULL;
   z = d ? d->depth.tex : NULL;
   if (!c && !z)
      mtlsim_error("a pass with nothing to draw into");
   else if (c && (!(c->usage & USAGE_TARGET) || !color_drawable(c->format) || c->levels != 1))
      mtlsim_error("a pass into a texture that was not made to be drawn into");
   else if (z && (!(z->usage & USAGE_TARGET) || !is_depth(z) || (c && (z->w != c->w || z->h != c->h))))
      mtlsim_error("a pass whose depth is not a depth texture of the colour's size (%ux%u, %ux%u)", z->w, z->h,
            c ? c->w : 0, c ? c->h : 0);
   else if (z != d->stencil.tex)
      mtlsim_error("a pass whose stencil is not its depth's");
   else if ((c && d->color.store != 1) || (z && d->depth.store != 1))
      mtlsim_error("a pass that does not store what it draws");
   else
   {
      e->color = d->color.tex;
      e->depth = d->depth.tex;
      e->st.vp.width  = target_of(e)->w;
      e->st.vp.height = target_of(e)->h;
      e->st.vp.zfar   = 1.0;
      e->changed      = 1;
      op = cmd_op(e->cmd, OP_PASS);
      op->color = e->color; op->depth = e->depth;
      op->color_load = d->color.load; op->depth_load = d->depth.load; op->stencil_load = d->stencil.load;
      op->stencil_store = d->stencil.store; op->clear_stencil = d->stencil.clear_stencil;
      op->clear = d->color.clear; op->clear_depth = d->depth.clear_depth;
      cmd_hold(e->cmd, e->color); cmd_hold(e->cmd, e->depth);
   }
   return &e->o;
}

static void render_pso(id o, SEL s, id v)
{
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_pso_t *p = (sim_pso_t *)v;
   (void)s;
   if (!enc_open(e, "setRenderPipelineState:") || !target_of(e))
      return;
   if (!p)
      mtlsim_error("no pipeline state");
   else if (p->color.format != (e->color ? e->color->format : 0))
      mtlsim_error("a pipeline state for colour format %u in a pass into %u", p->color.format,
            e->color ? e->color->format : 0);
   else if (p->depth_format != (e->depth ? e->depth->format : 0))
      mtlsim_error("a pipeline state for depth format %u in a pass with %u", p->depth_format,
            e->depth ? e->depth->format : 0);
   else
      e->st.pso = p;
   e->changed = 1;
}
#define CHANGE(o) (((sim_encoder_t *)(o))->changed = 1, &((sim_encoder_t *)(o))->st)
static void render_dss(id o, SEL s, id v) { (void)s; CHANGE(o)->dss = (sim_dss_t *)v; }
static void render_ref(id o, SEL s, unsigned v) { (void)s; CHANGE(o)->ref = v; }
static void render_constant(id o, SEL s, float r, float g, float b, float a)
{
   float *c = CHANGE(o)->constant;
   (void)s;
   c[0] = r; c[1] = g; c[2] = b; c[3] = a;
}
static void render_viewport(id o, SEL s, mtl_viewport_t vp)
{
   (void)s;
   if (vp.width <= 0.0 || vp.height <= 0.0)
      mtlsim_error("a viewport of %gx%g", vp.width, vp.height);
   CHANGE(o)->vp = vp;
}
static void render_scissor(id o, SEL s, mtl_rect_t r)
{
   const sim_texture_t *t = target_of((sim_encoder_t *)o);
   sim_state_t *st = CHANGE(o);
   (void)s;
   if (!t)
      return;
   if (!r.width || !r.height || r.x + r.width > t->w || r.y + r.height > t->h)
   {
      mtlsim_error("a scissor rectangle of no size, or outside what is drawn into: %lux%lu at %lu,%lu of %ux%u",
            r.width, r.height, r.x, r.y, t->w, t->h);
      return;
   }
   st->scissor   = r;
   st->scissored = 1;
}
static void render_vbuf(id o, SEL s, id b, nsuint off, nsuint i)
{
   sim_state_t *st = CHANGE(o);
   (void)s;
   if (i >= VS_BUFFERS || !b || off >= ((sim_buffer_t *)b)->length || off % 4)
   {
      mtlsim_error("setVertexBuffer: nothing, or past its end, or index %lu", i);
      return;
   }
   st->vbuf[i] = (sim_buffer_t *)b;
   st->voff[i] = off;
}
static void render_voff(id o, SEL s, nsuint off, nsuint i)
{
   sim_state_t *st = CHANGE(o);
   (void)s;
   if (i >= VS_BUFFERS || !st->vbuf[i] || off >= st->vbuf[i]->length || off % 4)
      mtlsim_error("setVertexBufferOffset: with no buffer there, or past its end");
   else
      st->voff[i] = off;
}
static void render_vbytes(id o, SEL s, const void *p, nsuint n, nsuint i)
{
   sim_state_t *st = CHANGE(o);
   (void)s;
   if (i >= VS_BUFFERS || !n || n > MAX_BYTES)
   {
      mtlsim_error("setVertexBytes: %lu at index %lu", n, i);
      return;
   }
   memcpy(st->vbytes[i], p, n);
   st->vlen[i] = (unsigned)n;
}
static void render_fbytes(id o, SEL s, const void *p, nsuint n, nsuint i)
{
   sim_state_t *st = CHANGE(o);
   (void)s;
   if (i >= FS_BUFFERS || !n || n > MAX_BYTES)
   {
      mtlsim_error("setFragmentBytes: %lu at index %lu", n, i);
      return;
   }
   memcpy(st->fbytes[i], p, n);
   st->flen[i] = (unsigned)n;
}
static void render_ftex(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i < FS_TEXTURES)
      CHANGE(o)->ftex[i] = (sim_texture_t *)t;
}
static void render_fsamp(id o, SEL s, id t, nsuint i)
{
   (void)s;
   if (i < FS_TEXTURES)
      CHANGE(o)->fsamp[i] = (sim_sampler_t *)t;
}
static void render_barrier(id o, SEL s)
{
   (void)s;
   if (mtlsim_apple)
      mtlsim_error("a texture barrier on one of Apple's GPUs");
   ((sim_encoder_t *)o)->dirty = 0;
}
static BOOL render_responds(id o, SEL s, SEL which)
{
   if (!strcmp(which->name, "textureBarrier"))
      return (BOOL)(mtlsim_barriers && !mtlsim_apple);
   return m_responds(o, s, which);
}

/* what the functions of the draw's pipeline state read is there */
static int draw_ok(sim_encoder_t *e)
{
   const sim_state_t *st = &e->st;
   const mtlsim_function_t *fn[2];
   unsigned i, k;
   if (!target_of(e))
      return 0;
   if (!st->pso)
   {
      mtlsim_error("a draw with no pipeline state");
      return 0;
   }
   fn[0] = st->pso->vs;
   fn[1] = st->pso->fs;
   for (k = 0; k < 2; k++)
      for (i = 0; i < fn[k]->num_args; i++)
      {
         const mtlsim_arg_t *a = &fn[k]->args[i];
         if (a->kind == MTLSIM_BUFFER && !(k ? st->flen[a->index] : st->vlen[a->index])
               && !(k == 0 && st->vbuf[a->index]))
         {
            mtlsim_error("%s reads buffer %d: none is set", fn[k]->name, a->index);
            return 0;
         }
         if (a->kind == MTLSIM_TEXTURE)
         {
            const sim_texture_t *t = st->ftex[a->index];
            if (!t || !t->o.refs || !(t->usage & USAGE_READ))
            {
               mtlsim_error("%s reads texture %d: %s", fn[k]->name, a->index, !t ? "none is set"
                     : !t->o.refs ? "it was released" : "it was not made to be read");
               return 0;
            }
            if (t == e->depth || (t == e->color && (mtlsim_apple || e->dirty)))
            {
               mtlsim_error("%s reads texture %d: it is what the pass draws into%s", fn[k]->name, a->index,
                     t == e->color && !mtlsim_apple ? ", with no barrier since the last draw" : "");
               return 0;
            }
         }
         else if (a->kind == MTLSIM_SAMPLER && !st->fsamp[a->index])
         {
            mtlsim_error("%s reads sampler %d: none is set", fn[k]->name, a->index);
            return 0;
         }
      }
   return 1;
}

static void render_draw(id o, SEL s, nsuint prim, nsuint count, nsuint type, id indices, nsuint ioff)
{
   static const unsigned char each[4] = { 1, 2, 0, 3 };
   sim_encoder_t *e = (sim_encoder_t *)o;
   sim_buffer_t *b = (sim_buffer_t *)indices;
   sim_op_t *op;
   unsigned i;
   (void)s;
   if (!enc_open(e, "a draw") || !draw_ok(e))
      return;
   if (prim > 3 || !each[prim] || !count || count % each[prim])
   {
      mtlsim_error("a draw of %lu indices as primitive %lu", count, prim);
      return;
   }
   if (type || !b || ioff % 2 || ioff + count * 2 > b->length)
   {
      mtlsim_error("a draw with indices outside their buffer");
      return;
   }
   if (e->changed || !e->last)
   {
      e->last = (sim_state_t *)malloc(sizeof(e->st));
      memcpy(e->last, &e->st, sizeof(e->st));
      cmd_hold(e->cmd, e->st.pso); cmd_hold(e->cmd, e->st.dss);
      for (i = 0; i < VS_BUFFERS; i++)
         cmd_hold(e->cmd, e->st.vbuf[i]);
      for (i = 0; i < FS_TEXTURES; i++)
      {
         cmd_hold(e->cmd, e->st.ftex[i]);
         cmd_hold(e->cmd, e->st.fsamp[i]);
      }
      e->changed = 0;
   }
   op = cmd_op(e->cmd, OP_DRAW);
   op->st = e->last;
   op->prim = (unsigned)prim; op->count = count; op->ioff = ioff; op->sbuf = b;
   op->color = e->color; op->depth = e->depth;
   cmd_hold(e->cmd, b);
   e->dirty = 1;
}

/* --- drawing ------------------------------------------------------------ */

static int discarded;
void mtlsim_discard(void) { discarded = 1; }

/* Which level a sample reads, and what a derivative is, is a matter of the
 * neighbouring pixels. A GPU runs a fragment function for four pixels at
 * once to know; here a pixel is run again where it turns out to need them,
 * after the first of the four and the ones beside and below that, whose
 * values are only noted. */
#define MAX_NOTES 64
enum { RUN_FIRST, RUN_ACROSS, RUN_DOWN, RUN_PIXEL };
static int run_what, quad_known, quad_wanted;
static unsigned note_no, notes[3];
static float noted[4][MAX_NOTES][2];

static int note(float x, float y, float *dx, float *dy)
{
   const unsigned k = note_no++;
   unsigned i;
   if (k >= MAX_NOTES)
      return 0;
   noted[run_what][k][0] = x;
   noted[run_what][k][1] = y;
   if (run_what != RUN_PIXEL)
      return 0;
   quad_wanted = 1;
   if (!quad_known || k >= notes[RUN_FIRST] || k >= notes[RUN_ACROSS] || k >= notes[RUN_DOWN])
      return 0;
   for (i = 0; i < 2; i++)
   {
      dx[i] = noted[RUN_ACROSS][k][i] - noted[RUN_FIRST][k][i];
      dy[i] = noted[RUN_DOWN][k][i] - noted[RUN_FIRST][k][i];
   }
   return 1;
}

void mtlsim_derivative(int down, float x, float y, float *out)
{
   float dx[2] = { 0 }, dy[2] = { 0 };
   note(x, y, dx, dy);
   out[0] = down ? dy[0] : dx[0];
   out[1] = down ? dy[1] : dx[1];
}

void mtlsim_read(const void *texture, int x, int y, int level, float *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   if (level < 0 || (unsigned)level >= t->levels || x < 0 || y < 0 || (unsigned)x >= level_side(t->w, (unsigned)level)
         || (unsigned)y >= level_side(t->h, (unsigned)level))
      memset(out, 0, 16);  /* (Metal says nothing of what this is) */
   else
      texel_get(t, (unsigned)level, (unsigned)x, (unsigned)y, out);
}

int mtlsim_size(const void *texture, int side, int level)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   return (int)level_side(side ? t->h : t->w, (unsigned)level);
}

static int wrap(int v, int n, int repeat)
{
   if (repeat)
   {
      v %= n;
      return v < 0 ? v + n : v;
   }
   return v < 0 ? 0 : v >= n ? n - 1 : v;
}

static void sample_level(const sim_texture_t *t, const sim_sampler_t *sm, unsigned linear, unsigned level,
      float u, float v, float *out)
{
   const int w = (int)level_side(t->w, level), h = (int)level_side(t->h, level);
   float x, y;
   /* (a repeated coordinate is brought down first, or a large one has no
    * fraction left) */
   if (sm->repeat_s) u -= floorf(u);
   if (sm->repeat_t) v -= floorf(v);
   x = u * (float)w; y = v * (float)h;
   if (!(fabsf(x) < 1e8f)) x = 0.0f;
   if (!(fabsf(y) < 1e8f)) y = 0.0f;
   if (!linear)
      texel_get(t, level, (unsigned)wrap((int)floorf(x), w, (int)sm->repeat_s),
            (unsigned)wrap((int)floorf(y), h, (int)sm->repeat_t), out);
   else
   {
      float fx = x - 0.5f, fy = y - 0.5f, c[4][4], ax, ay;
      int x0 = (int)floorf(fx), y0 = (int)floorf(fy), i;
      int xa = wrap(x0, w, (int)sm->repeat_s), xb = wrap(x0 + 1, w, (int)sm->repeat_s);
      int ya = wrap(y0, h, (int)sm->repeat_t), yb = wrap(y0 + 1, h, (int)sm->repeat_t);
      if (is_depth(t))
         mtlsim_error("a depth texture filtered, which not every GPU does");
      /* (eighths of a bit, as GPUs have them) */
      ax = floorf((fx - (float)x0) * 256.0f + 0.5f) / 256.0f;
      ay = floorf((fy - (float)y0) * 256.0f + 0.5f) / 256.0f;
      texel_get(t, level, (unsigned)xa, (unsigned)ya, c[0]);
      texel_get(t, level, (unsigned)xb, (unsigned)ya, c[1]);
      texel_get(t, level, (unsigned)xa, (unsigned)yb, c[2]);
      texel_get(t, level, (unsigned)xb, (unsigned)yb, c[3]);
      for (i = 0; i < 4; i++)
         out[i] = (c[0][i] * (1.0f - ax) + c[1][i] * ax) * (1.0f - ay)
                + (c[2][i] * (1.0f - ax) + c[3][i] * ax) * ay;
   }
}

void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int given, float level, float *out)
{
   const sim_texture_t *t = (const sim_texture_t *)texture;
   const sim_sampler_t *sm = (const sim_sampler_t *)sampler;
   const float last = (float)(t->levels - 1);
   unsigned linear;
   if (!given)
   {
      level = 0.0f;
      if (t->levels > 1 || sm->min != sm->mag)
      {
         float dx[2], dy[2];
         if (note(u, v, dx, dy))
         {
            const float a = dx[0] * (float)t->w, b = dx[1] * (float)t->h;
            const float c = dy[0] * (float)t->w, d = dy[1] * (float)t->h;
            const float most = fmaxf(a * a + b * b, c * c + d * d);
            level = most > 0.0f ? 0.5f * log2f(most) : -100.0f;
         }
      }
   }
   if (!(level < sm->max_lod))
      level = sm->max_lod;
   linear = level > 0.0f ? sm->min : sm->mag;
   if (!sm->mip || !(level > 0.0f))
      level = 0.0f;
   if (level > last)
      level = last;
   if (sm->mip == 1)
      level = ceilf(level + 0.5f) - 1.0f;
   sample_level(t, sm, linear, (unsigned)level, u, v, out);
   if (level > floorf(level))
   {
      const float a = level - floorf(level);
      float next[4];
      int i;
      sample_level(t, sm, linear, (unsigned)level + 1, u, v, next);
      for (i = 0; i < 4; i++)
         out[i] = out[i] * (1.0f - a) + next[i] * a;
   }
}

#define MAX_OUTS 8
typedef struct { float v[MAX_OUTS][4]; float pos[4]; float size; } sim_vertex_t;

static void run_vertex(const sim_op_t *op, unsigned index, sim_vertex_t *out)
{
   const mtlsim_function_t *f = op->st->pso->vs;
   float in[4][4];
   void *ptr[8];
   unsigned i, nin = 0, nptr = 0;
   for (i = 0; i < f->num_args; i++)
   {
      const mtlsim_arg_t *a = &f->args[i];
      if (a->kind == MTLSIM_VERTEX_ID)
         memcpy(in[nin++], &index, 4);
      else if (a->kind == MTLSIM_BUFFER)
         ptr[nptr++] = op->st->vlen[a->index] ? (void *)op->st->vbytes[a->index]
            : op->st->vbuf[a->index]->bytes + op->st->voff[a->index];
   }
   memset(out, 0, sizeof(*out));
   out->size = 1.0f;
   f->run(&in[0][0], ptr, &out->v[0][0]);
   for (i = 0; i < f->num_outs; i++)
      if (f->outs[i].kind == MTLSIM_POSITION)
         memcpy(out->pos, out->v[i], 16);
      else if (f->outs[i].kind == MTLSIM_POINT_SIZE)
         out->size = out->v[i][0];
}

static float blend_factor(unsigned f, int i, const float *src, const float *src1, const float *dst, const float *k)
{
   switch (f)
   {
      case 0: return 0.0f;
      case 1: return 1.0f;
      case 2: return src[i];
      case 3: return 1.0f - src[i];
      case 4: return src[3];
      case 5: return 1.0f - src[3];
      case 6: return dst[i];
      case 7: return 1.0f - dst[i];
      case 8: return dst[3];
      case 9: return 1.0f - dst[3];
      case 11: return k[i];
      case 12: return 1.0f - k[i];
      case 15: return src1[i];
      case 16: return 1.0f - src1[i];
      case 17: return src1[3];
      case 18: return 1.0f - src1[3];
      default: break;
   }
   mtlsim_error("blend factor %u", f);
   return 1.0f;
}

/* How a target's channels are kept, for a blend's inputs: GPUs blend in
 * the target's precision */
static float as_kept(const sim_texture_t *t, float v)
{
   const float most = t->format == FMT_RGBA16 ? 65535.0f : 255.0f;
   return rintf(unit(v) * most) / most;
}

static int compares(unsigned compare, float a, float b)
{
   switch (compare)
   {
      case 0: return 0;
      case 1: return a < b;
      case 2: return a == b;
      case 3: return a <= b;
      case 4: return a > b;
      case 5: return a != b;
      case 6: return a >= b;
      default: break;
   }
   return 1;
}

/* A primitive's fragments: where it is and what comes of its varyings */
typedef struct
{
   const sim_op_t *op;
   const sim_vertex_t *v[3];
   double z[3];
   double b[3];            /* of the pixel at hand */
   double dbx[3], dby[3];  /* what a step across and down adds to b */
} sim_prim_t;

static void run_fragment(const sim_prim_t *t, int x, int y, const double *b, float res[4][4])
{
   const sim_state_t *st = t->op->st;
   const mtlsim_function_t *f = st->pso->fs;
   float in[16][4];
   void *ptr[12];
   unsigned a, nin = 0, nptr = 0;
   int c;
   for (a = 0; a < f->num_args; a++)
   {
      const mtlsim_arg_t *arg = &f->args[a];
      switch (arg->kind)
      {
         case MTLSIM_VARYING:
         {
            const int slot = st->pso->link[a];
            float *v = in[nin++];
            if (arg->flags & MTLSIM_FLAT)
               memcpy(v, t->v[0]->v[slot], 16);
            else   /* (every w is 1 here) */
               for (c = 0; c < 4; c++)
                  v[c] = (float)(b[0] * t->v[0]->v[slot][c] + b[1] * t->v[1]->v[slot][c] + b[2] * t->v[2]->v[slot][c]);
            break;
         }
         case MTLSIM_POSITION:
         {
            float *v = in[nin++];
            v[0] = (float)x + 0.5f; v[1] = (float)y + 0.5f;
            v[2] = (float)(b[0] * t->z[0] + b[1] * t->z[1] + b[2] * t->z[2]);
            v[3] = 1.0f;
            break;
         }
         case MTLSIM_TARGET:
            if (mtlsim_fetch == 2)
               memset(in[nin++], 0, 16);
            else
               texel_get(t->op->color, 0, (unsigned)x, (unsigned)y, in[nin++]);
            break;
         case MTLSIM_BUFFER:
            ptr[nptr++] = (void *)st->fbytes[arg->index];
            break;
         case MTLSIM_TEXTURE:
            ptr[nptr++] = st->ftex[arg->index];
            break;
         case MTLSIM_SAMPLER:
            ptr[nptr++] = st->fsamp[arg->index];
            break;
         default:
            break;
      }
   }
   discarded = 0;
   note_no   = 0;
   f->run(&in[0][0], ptr, &res[0][0]);
}

static void put_fragment(const sim_prim_t *t, int x, int y)
{
   const sim_op_t *op = t->op;
   const sim_state_t *st = op->st;
   const sim_pso_t *p = st->pso;
   const sim_texture_t *target = op->color ? op->color : op->depth;
   float res[4][4], z;
   int i;

   if (x < 0 || y < 0 || x >= (int)target->w || y >= (int)target->h)
      return;
   if (st->scissored && (x < (int)st->scissor.x || y < (int)st->scissor.y || x >= (int)(st->scissor.x + st->scissor.width)
         || y >= (int)(st->scissor.y + st->scissor.height)))
      return;

   memset(res, 0, sizeof(res));
   run_what = RUN_PIXEL;
   quad_wanted = quad_known = 0;
   run_fragment(t, x, y, t->b, res);
   if (quad_wanted)
   {
      /* the pixel's four, of which this may be any */
      double q[3];
      const int ox = x & 1, oy = y & 1;
      for (run_what = RUN_FIRST; run_what <= RUN_DOWN; run_what++)
      {
         const int ax = (run_what == RUN_ACROSS) - ox, ay = (run_what == RUN_DOWN) - oy;
         for (i = 0; i < 3; i++)
            q[i] = t->b[i] + ax * t->dbx[i] + ay * t->dby[i];
         run_fragment(t, x + ax, y + ay, q, res);
         notes[run_what] = note_no;
      }
      run_what   = RUN_PIXEL;
      quad_known = 1;
      memset(res, 0, sizeof(res));
      run_fragment(t, x, y, t->b, res);
   }
   if (discarded)
      return;

   z = p->outs[2] >= 0 ? unit(res[p->outs[2]][0]) : (float)(t->b[0] * t->z[0] + t->b[1] * t->z[1] + t->b[2] * t->z[2]);
   if (op->depth && st->dss)
   {
      const size_t at = (size_t)y * op->depth->w + (size_t)x;
      float *there = (float *)op->depth->level[0] + at;
      const sim_dss_t *d = st->dss;
      if (d->stencil && !compares(d->st_compare, (float)(st->ref & 255), (float)op->depth->stencil[at]))
         return;
      if (!compares(d->compare, z, *there))
         return;
      if (d->stencil && d->st_pass)
         op->depth->stencil[at] = d->st_pass == 1 ? 0 : (unsigned char)st->ref;
      if (d->write)
         *there = z;
   }
   if (!op->color || !p->color.mask)
      return;
   if (p->color.blend)
   {
      float src[4], src1[4] = { 0 }, k[4], dst[4], out[4];
      texel_get(op->color, 0, (unsigned)x, (unsigned)y, dst);
      for (i = 0; i < 4; i++)
      {
         src[i] = as_kept(op->color, res[p->outs[0]][i]);
         k[i]   = unit(st->constant[i]);
         if (p->outs[1] >= 0)
            src1[i] = unit(res[p->outs[1]][i]);
      }
      for (i = 0; i < 4; i++)
      {
         const unsigned op_ = i < 3 ? p->color.op_rgb : p->color.op_a;
         const float s = src[i] * blend_factor(i < 3 ? p->color.src_rgb : p->color.src_a, i, src, src1, dst, k);
         const float d = dst[i] * blend_factor(i < 3 ? p->color.dst_rgb : p->color.dst_a, i, src, src1, dst, k);
         out[i] = op_ == 0 ? s + d : op_ == 1 ? s - d : d - s;
         if (op_ > 2)
            mtlsim_error("blend operation %u", op_);
      }
      texel_put(op->color, (unsigned)x, (unsigned)y, out, p->color.mask);
   }
   else
      texel_put(op->color, (unsigned)x, (unsigned)y, res[p->outs[0]], p->color.mask);
}

static int64_t edge(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
{
   return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

/* on the screen, and its depth; 0 if it is nowhere */
static int place(const sim_op_t *op, const sim_vertex_t *v, double *x, double *y, double *z)
{
   const mtl_viewport_t *vp = &op->st->vp;
   if (v->pos[3] != 1.0f)
      mtlsim_error("a vertex with a w of %g", v->pos[3]);
   *x = vp->x + (v->pos[0] + 1.0) * 0.5 * vp->width;
   *y = vp->y + (1.0 - v->pos[1]) * 0.5 * vp->height;
   *z = vp->znear + v->pos[2] * (vp->zfar - vp->znear);
   return fabs(*x) < 1e7 && fabs(*y) < 1e7 && v->pos[2] >= 0.0f && v->pos[2] <= 1.0f;
}

static void draw_triangle(const sim_op_t *op, const sim_vertex_t *corners[3])
{
   const sim_texture_t *target = op->color ? op->color : op->depth;
   sim_prim_t t;
   double sx[3], sy[3];
   int64_t fx[3], fy[3], area, bias[3];
   int minx, miny, maxx, maxy, x, y, i;
   int at[3] = { 0, 1, 2 };

   t.op = op;
   for (i = 0; i < 3; i++)
   {
      t.v[i] = corners[i];
      /* (nothing the renderer draws is cut by the near and far planes) */
      if (!place(op, corners[i], &sx[i], &sy[i], &t.z[i]))
         return;
      fx[i] = (int64_t)floor(sx[i] * 256.0 + 0.5);
      fy[i] = (int64_t)floor(sy[i] * 256.0 + 0.5);
   }
   area = edge(fx[0], fy[0], fx[1], fy[1], fx[2], fy[2]);
   if (!area)
      return;
   if (area < 0)
   {
      at[1] = 2; at[2] = 1;
      area  = -area;
   }
   /* the top left rule: a point on an edge is the triangle's whose edge
    * is its top or its left one. bias[i] is of the edge across from the
    * i-th corner in clockwise order. */
   for (i = 0; i < 3; i++)
   {
      const int a = at[(i + 1) % 3], b = at[(i + 2) % 3];
      const int64_t dx = fx[b] - fx[a], dy = fy[b] - fy[a];
      bias[i] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
      t.dbx[at[i]] = -(double)dy * 256.0 / (double)area;
      t.dby[at[i]] = (double)dx * 256.0 / (double)area;
   }
   minx = (int)floor(fmin(sx[0], fmin(sx[1], sx[2]))); maxx = (int)ceil(fmax(sx[0], fmax(sx[1], sx[2])));
   miny = (int)floor(fmin(sy[0], fmin(sy[1], sy[2]))); maxy = (int)ceil(fmax(sy[0], fmax(sy[1], sy[2])));
   if (minx < 0) minx = 0;
   if (miny < 0) miny = 0;
   if (maxx > (int)target->w - 1) maxx = (int)target->w - 1;
   if (maxy > (int)target->h - 1) maxy = (int)target->h - 1;
   if (op->st->scissored)
   {
      const mtl_rect_t *sc = &op->st->scissor;
      if (minx < (int)sc->x) minx = (int)sc->x;
      if (miny < (int)sc->y) miny = (int)sc->y;
      if (maxx > (int)(sc->x + sc->width) - 1) maxx = (int)(sc->x + sc->width) - 1;
      if (maxy > (int)(sc->y + sc->height) - 1) maxy = (int)(sc->y + sc->height) - 1;
   }
   for (y = miny; y <= maxy; y++)
      for (x = minx; x <= maxx; x++)
      {
         const int64_t px = (int64_t)x * 256 + 128, py = (int64_t)y * 256 + 128;
         int64_t e[3];
         for (i = 0; i < 3; i++)
         {
            const int a = at[(i + 1) % 3], b = at[(i + 2) % 3];
            e[i] = edge(fx[a], fy[a], fx[b], fy[b], px, py);
            if (e[i] + bias[i] < 0)
               break;
         }
         if (i < 3)
            continue;
         for (i = 0; i < 3; i++)
            t.b[at[i]] = (double)e[i] / (double)area;
         put_fragment(&t, x, y);
      }
}

static void draw_line(const sim_op_t *op, const sim_vertex_t *ends[2])
{
   sim_prim_t t;
   double ax, ay, bx, by, len;
   int i, step, tall;
   memset(&t, 0, sizeof(t));
   t.op = op;
   t.v[0] = ends[0]; t.v[1] = ends[1]; t.v[2] = ends[1];
   if (!place(op, ends[0], &ax, &ay, &t.z[0]) || !place(op, ends[1], &bx, &by, &t.z[1]))
      return;
   t.z[2] = t.z[1];
   /* The diamond exit rule: a pixel is the line's if the line leaves the
    * diamond around its middle. One no steeper than the diamond's sides
    * is in the diamond of each middle it passes over, or never; what is
    * left are its ends: one that starts in a diamond leaves it, one that
    * ends in it does not. */
   tall = fabs(bx - ax) < fabs(by - ay);
   if (tall)
   {
      double s;
      s = ax; ax = ay; ay = s;
      s = bx; bx = by; by = s;
   }
   len = bx - ax;
   if (len == 0.0)
      return;
   step = len > 0.0 ? 1 : -1;
   for (i = (int)floor(ax) - step; step > 0 ? i <= (int)floor(bx) : i >= (int)floor(bx); i += step)
   {
      const double c = i + 0.5, f = (c - ax) / len, m = ay + (by - ay) * f, r = floor(m) + 0.5;
      const int starts = fabs(ax - c) + fabs(ay - r) < 0.5, ends = fabs(bx - c) + fabs(by - r) < 0.5;
      if (ends || (!starts && !(f >= 0.0 && f < 1.0)))
         continue;
      t.b[0] = 1.0 - f; t.b[1] = f;
      if (tall)
         put_fragment(&t, (int)floor(m), i);
      else
         put_fragment(&t, i, (int)floor(m));
   }
}

static void draw_point(const sim_op_t *op, const sim_vertex_t *v)
{
   sim_prim_t t;
   double x, y;
   int i, j, n;
   memset(&t, 0, sizeof(t));
   t.op = op;
   t.v[0] = t.v[1] = t.v[2] = v;
   t.b[0] = 1.0;
   if (!place(op, v, &x, &y, &t.z[0]))
      return;
   n = (int)ceil(v->size);
   for (j = 0; j < n; j++)
      for (i = 0; i < n; i++)
         put_fragment(&t, (int)floor(x - v->size * 0.5 + 0.5) + i, (int)floor(y - v->size * 0.5 + 0.5) + j);
}

static void run_draw(const sim_op_t *op)
{
   const unsigned short *index = (const unsigned short *)(op->sbuf->bytes + op->ioff);
   const unsigned each = op->prim == 3 ? 3 : op->prim + 1;
   sim_vertex_t v[3];
   const sim_vertex_t *p[3];
   nsuint i;
   unsigned k;
   p[0] = &v[0]; p[1] = &v[1]; p[2] = &v[2];
   for (i = 0; i + each <= op->count; i += each)
   {
      for (k = 0; k < each; k++)
         run_vertex(op, index[i + k], &v[k]);
      if (each == 3)
         draw_triangle(op, p);
      else if (each == 2)
         draw_line(op, p);
      else
         draw_point(op, p[0]);
   }
}

static void run_pass(const sim_op_t *op)
{
   unsigned x, y;
   size_t i, n;
   if (op->color && op->color_load != LOAD_LOAD)
   {
      float c[4];
      c[0] = (float)op->clear.red; c[1] = (float)op->clear.green;
      c[2] = (float)op->clear.blue; c[3] = (float)op->clear.alpha;
      if (op->color_load == LOAD_CLEAR)
      {
         for (y = 0; y < op->color->h; y++)
            for (x = 0; x < op->color->w; x++)
               texel_put(op->color, x, y, c, 15);
      }
      else /* what is not loaded is gone: something that shows where it is read */
         memset(op->color->level[0], 0xA7, (size_t)op->color->w * op->color->h * texel_size(op->color->format));
   }
   if (!op->depth)
      return;
   n = (size_t)op->depth->w * op->depth->h;
   for (i = 0; op->depth_load != LOAD_LOAD && i < n; i++)
      ((float *)op->depth->level[0])[i] = op->depth_load == LOAD_CLEAR ? (float)op->clear_depth : 0.625f;
   if (op->stencil_load != LOAD_LOAD)
      memset(op->depth->stencil, op->stencil_load == LOAD_CLEAR ? (int)op->clear_stencil : 0xA7, n);
}

static void run_mips(sim_texture_t *t)
{
   unsigned level, x, y, c;
   for (level = 1; level < t->levels; level++)
   {
      const unsigned pw = level_side(t->w, level - 1), ph = level_side(t->h, level - 1);
      const unsigned w = level_side(t->w, level), h = level_side(t->h, level);
      const unsigned char *from = (const unsigned char *)t->level[level - 1];
      unsigned char *to = (unsigned char *)t->level[level];
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            const unsigned xa = pw > 1 ? x * 2 : 0, xb = pw > 1 ? xa + 1 : 0;
            const unsigned ya = ph > 1 ? y * 2 : 0, yb = ph > 1 ? ya + 1 : 0;
            for (c = 0; c < 4; c++)
               to[(y * w + x) * 4 + c] = (unsigned char)((from[(ya * pw + xa) * 4 + c] + from[(ya * pw + xb) * 4 + c]
                     + from[(yb * pw + xa) * 4 + c] + from[(yb * pw + xb) * 4 + c] + 2) / 4);
         }
   }
}

static void cmd_run(sim_cmd_t *c)
{
   unsigned i, y;
   for (i = 0; i < c->num_ops; i++)
   {
      const sim_op_t *op = &c->ops[i];
      const sim_texture_t *a = op->stex, *b = op->dtex;
      const size_t texel = b ? texel_size(b->format) : a ? texel_size(a->format) : 0;
      const size_t from = a ? level_blocks(a, a->w, op->slevel) * texel : 0;
      const size_t to = b ? level_blocks(b, b->w, op->dlevel) * texel : 0;
      switch (op->kind)
      {
         case OP_PASS:
            mtlsim_passes++;
            run_pass(op);
            break;
         case OP_DRAW:
            mtlsim_draws++;
            run_draw(op);
            break;
         case OP_BUF_TEX:
            for (y = 0; y < op->h; y++)
               memcpy((char *)b->level[op->dlevel] + (op->y + y) * to + op->x * texel,
                     op->sbuf->bytes + op->soff + op->pitch * y, op->w);
            break;
         case OP_TEX_TEX:
            for (y = 0; y < op->h; y++)
            {
               memcpy((char *)b->level[op->dlevel] + (op->y + y) * to + op->x * texel,
                     (const char *)a->level[op->slevel] + (op->sy + y) * from + op->sx * texel, op->w * texel);
               if (a->stencil)
                  memcpy(b->stencil + (size_t)(op->y + y) * b->w + op->x, a->stencil + (size_t)(op->sy + y) * a->w + op->sx,
                        op->w);
            }
            break;
         case OP_TEX_BUF:
            for (y = 0; y < op->h; y++)
               memcpy(op->dbuf->bytes + op->doff + op->pitch * y,
                     (const char *)a->level[op->slevel] + (op->sy + y) * from + op->sx * texel, op->w * texel);
            break;
         case OP_MIPS:
            run_mips(op->dtex);
            break;
         default:
            break;
      }
   }
   c->status = 4;
   cmd_done(c);
}

/* the GPU gets to all but the newest `lag` */
void mtlsim_advance(id queue, unsigned lag)
{
   sim_queue_t *q = (sim_queue_t *)queue;
   unsigned i, n;
   if (!q || q->num_pending <= lag)
      return;
   n = q->num_pending - lag;
   for (i = 0; i < n; i++)
   {
      cmd_run(q->pending[i]);
      drop(q->pending[i]);
   }
   memmove(q->pending, q->pending + n, sizeof(q->pending[0]) * lag);
   q->num_pending = lag;
}

static void cmd_commit(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   (void)s;
   if (c->status)
   {
      mtlsim_error("a command buffer committed twice");
      return;
   }
   if (c->encoding)
      mtlsim_error("a command buffer committed with an encoder open");
   c->status = 2;
   q->open--;
   if (q->num_pending == q->cap_pending)
      q->pending = (sim_cmd_t **)realloc(q->pending, sizeof(q->pending[0]) * (q->cap_pending = q->cap_pending * 2 + 16));
   q->pending[q->num_pending++] = (sim_cmd_t *)keep(c);
}
static nsuint cmd_status(id o, SEL s) { (void)s; return (nsuint)((const sim_cmd_t *)o)->status; }
static id cmd_error(id o, SEL s) { (void)o; (void)s; return NULL; }
static void cmd_wait(id o, SEL s)
{
   sim_cmd_t *c = (sim_cmd_t *)o;
   sim_queue_t *q = c->queue;
   unsigned i;
   (void)s;
   mtlsim_waits++;
   if (!c->status)
   {
      mtlsim_error("waiting for a command buffer that was not committed");
      return;
   }
   for (i = 0; i < q->num_pending; i++)
      if (q->pending[i] == c)
      {
         mtlsim_advance(&q->o, q->num_pending - i - 1);
         return;
      }
}

/* --- the device --------------------------------------------------------- */

static BOOL device_family(id o, SEL s, long family)
{
   (void)o; (void)s;
   return (BOOL)(family == 1001 ? mtlsim_apple : family == 2002);
}
static BOOL device_bc(id o, SEL s) { (void)o; (void)s; return 1; }

id MTLCreateSystemDefaultDevice(void)
{
   return (id)obj_new(K_DEVICE, sizeof(struct objc_object), NULL);
}

static void method(sim_class_t *c, const char *sel, void *imp)
{
   c->imps[sel_registerName(sel) - sels] = (imp_t)imp;
}

static void sim_setup(void)
{
   sim_class_t *c;
   unsigned i;
   cls_color_array.name = "colour attachment array"; cls_color.name = "colour attachment";
   cls_pass_array.name = "pass attachment array"; cls_att.name = "pass attachment";
   for (i = 0; i < K_COUNT; i++)
   {
      classes[i].name = kind_name[i];
      method(&classes[i], "retain", m_retain);
      method(&classes[i], "release", m_release);
      method(&classes[i], "respondsToSelector:", i == K_RENDER ? (void *)render_responds : (void *)m_responds);
   }
   for (i = 0; i < 8; i++)
   {
      metas[i].name  = class_names[i];
      class_objs[i].isa  = &metas[i];
      class_objs[i].kind = K_CLASS;
      class_objs[i].refs = 1;
   }
   method(&metas[0], "new", pool_new);
   method(&classes[K_POOL], "drain", pool_drain);
   method(&metas[1], "stringWithUTF8String:", string_with);
   method(&classes[K_STRING], "UTF8String", string_utf8);
   method(&classes[K_STRING], "localizedDescription", string_self);
   method(&metas[2], "new", texdesc_new);
   method(&metas[3], "new", psodesc_new);
   method(&metas[4], "new", stdesc_new);
   method(&metas[5], "new", dsdesc_new);
   method(&metas[6], "new", sampdesc_new);
   method(&metas[7], "renderPassDescriptor", passdesc_make);

   c = &classes[K_DEVICE];
   method(c, "supportsFamily:", device_family);
   method(c, "supportsBCTextureCompression", device_bc);
   method(c, "newBufferWithLength:options:", device_new_buffer);
   method(c, "newTextureWithDescriptor:", device_new_texture);
   method(c, "newLibraryWithData:error:", device_new_library);
   method(c, "newRenderPipelineStateWithDescriptor:error:", device_new_pso);
   method(c, "newDepthStencilStateWithDescriptor:", device_new_dss);
   method(c, "newSamplerStateWithDescriptor:", device_new_sampler);
   method(c, "newCommandQueue", device_new_queue);
   method(&classes[K_LIBRARY], "newFunctionWithName:", library_new_function);
   method(&classes[K_BUFFER], "contents", buffer_contents);

   c = &classes[K_TEXDESC];
   method(c, "setPixelFormat:", texdesc_format);
   method(c, "setWidth:", texdesc_width);
   method(c, "setHeight:", texdesc_height);
   method(c, "setStorageMode:", texdesc_storage);
   method(c, "setUsage:", texdesc_usage);
   method(c, "setMipmapLevelCount:", texdesc_levels);
   c = &classes[K_PSODESC];
   method(c, "setVertexFunction:", psodesc_vs);
   method(c, "setFragmentFunction:", psodesc_fs);
   method(c, "setDepthAttachmentPixelFormat:", psodesc_depth);
   method(c, "setStencilAttachmentPixelFormat:", psodesc_stencil);
   method(c, "colorAttachments", psodesc_colors);
   method(&cls_color_array, "objectAtIndexedSubscript:", color_array_at);
   c = &cls_color;
   method(c, "setPixelFormat:", color_format);
   method(c, "setWriteMask:", color_mask);
   method(c, "setBlendingEnabled:", color_blend);
   method(c, "setSourceRGBBlendFactor:", color_src_rgb);
   method(c, "setDestinationRGBBlendFactor:", color_dst_rgb);
   method(c, "setSourceAlphaBlendFactor:", color_src_a);
   method(c, "setDestinationAlphaBlendFactor:", color_dst_a);
   method(c, "setRgbBlendOperation:", color_op_rgb);
   method(c, "setAlphaBlendOperation:", color_op_a);
   c = &classes[K_STDESC];
   method(c, "setStencilCompareFunction:", stdesc_compare);
   method(c, "setDepthStencilPassOperation:", stdesc_pass);
   c = &classes[K_DSDESC];
   method(c, "setDepthCompareFunction:", dsdesc_compare);
   method(c, "setDepthWriteEnabled:", dsdesc_write);
   method(c, "setFrontFaceStencil:", dsdesc_front);
   method(c, "setBackFaceStencil:", dsdesc_back);
   c = &classes[K_SAMPDESC];
   method(c, "setMinFilter:", sampdesc_min);
   method(c, "setMagFilter:", sampdesc_mag);
   method(c, "setMipFilter:", sampdesc_mip);
   method(c, "setSAddressMode:", sampdesc_s);
   method(c, "setTAddressMode:", sampdesc_t);
   method(c, "setLodMaxClamp:", sampdesc_lod);
   method(c, "setMaxAnisotropy:", sampdesc_aniso);
   c = &classes[K_PASSDESC];
   method(c, "colorAttachments", passdesc_colors);
   method(c, "depthAttachment", passdesc_depth);
   method(c, "stencilAttachment", passdesc_stencil);
   method(&cls_pass_array, "objectAtIndexedSubscript:", pass_array_at);
   c = &cls_att;
   method(c, "setTexture:", att_texture);
   method(c, "setLoadAction:", att_load);
   method(c, "setStoreAction:", att_store);
   method(c, "setClearColor:", att_clear);
   method(c, "setClearDepth:", att_clear_depth);
   method(c, "setClearStencil:", att_clear_stencil);

   method(&classes[K_QUEUE], "commandBuffer", queue_command_buffer);
   c = &classes[K_CMD];
   method(c, "blitCommandEncoder", cmd_blit);
   method(c, "renderCommandEncoderWithDescriptor:", cmd_render);
   method(c, "commit", cmd_commit);
   method(c, "status", cmd_status);
   method(c, "error", cmd_error);
   method(c, "waitUntilCompleted", cmd_wait);
   c = &classes[K_BLIT];
   method(c, "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_buf_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toTexture:destinationSlice:destinationLevel:destinationOrigin:", blit_tex_tex);
   method(c, "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
         "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:", blit_tex_buf);
   method(c, "generateMipmapsForTexture:", blit_mips);
   method(c, "endEncoding", enc_end);
   c = &classes[K_RENDER];
   method(c, "setRenderPipelineState:", render_pso);
   method(c, "setDepthStencilState:", render_dss);
   method(c, "setStencilReferenceValue:", render_ref);
   method(c, "setBlendColorRed:green:blue:alpha:", render_constant);
   method(c, "setViewport:", render_viewport);
   method(c, "setScissorRect:", render_scissor);
   method(c, "setVertexBuffer:offset:atIndex:", render_vbuf);
   method(c, "setVertexBufferOffset:atIndex:", render_voff);
   method(c, "setVertexBytes:length:atIndex:", render_vbytes);
   method(c, "setFragmentBytes:length:atIndex:", render_fbytes);
   method(c, "setFragmentTexture:atIndex:", render_ftex);
   method(c, "setFragmentSamplerState:atIndex:", render_fsamp);
   method(c, "textureBarrier", render_barrier);
   method(c, "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:", render_draw);
   method(c, "endEncoding", enc_end);
}
