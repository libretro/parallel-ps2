/* SPDX-License-Identifier: LGPL-3.0+ */

/* The motion of what the GS draws, for a frontend's temporal upscaler
 * (pgs_upscaler.h). MSVC C89. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pgs_upscaler.h"
#include "shaders/data_structures.h"

/* Frame buffers followed at once: a double buffer, what is copied into
 * it, and a few more */
#define PGS_UPS_BUFFERS 8
/* Frames of primitives at once: one each of those drawn into, the ones
 * their copies still read */
#define PGS_UPS_STORES 6
#define PGS_UPS_MAX_PRIMS 24576u
/* Vsyncs a frame buffer that is neither shown nor copied into one that
 * is stays followed */
#define PGS_UPS_KEEP 60
#define PGS_UPS_BUCKETS 16384u
/* Primitives with the same texture coordinates looked at for a match */
#define PGS_UPS_CANDIDATES 16
/* and how many of a bucket are passed over to find them */
#define PGS_UPS_STEPS 64
/* Farther than this in a frame, in native pixels, nothing is the same
 * thing */
#define PGS_UPS_FAR 128.0f
#define PGS_UPS_MAX_LAYERS 8u

/* A kept primitive's flags: PGS_UPSCALER_TRI_*, and */
#define PGS_UPS_SPRITE      16u
#define PGS_UPS_DEPTH_CLEAR 32u  /* (its area in q[0]) */
#define PGS_UPS_PERSPECTIVE 64u

#define PGS_UPS_NONE 0xffffffffu

/* As drawn: frame buffer pixels, before the jitter */
typedef struct pgs_ups_prim
{
	float x[3], y[3], z[3], q[3];
	uint32_t key;      /* its texture coordinates and state */
	uint32_t state;    /* its state */
	uint32_t flags;
} pgs_ups_prim;

/* A primitive of the frame shown before, in the picture's pixels, and
 * the next in the order drawn of its key's bucket and its state's */
typedef struct pgs_ups_prev
{
	float x[3], y[3], q[3];
	uint32_t key, state;
	uint32_t next_key, next_state;
	/* one of the next frame's is it; while the frame is shown, which of
	 * the one before it is */
	uint32_t claimed;
} pgs_ups_prev;

/* What was drawn into a buffer for one frame: over what was copied into
 * it, if anything was */
typedef struct pgs_ups_store
{
	pgs_ups_prim *prims;
	uint32_t count;
	uint32_t refs;
	struct pgs_ups_store *parent;
	uint32_t parent_count;
	/* here = there * scale + offset */
	float scale_x, scale_y, offset_x, offset_y;
	int32_t jitter_x, jitter_y;  /* 1/16 pixels */
	int jittered;
	uint32_t serial;
} pgs_ups_store;

typedef struct pgs_ups_buffer
{
	int used;
	uint32_t fbp;
	uint32_t zbp;            /* PGS_UPS_NONE: no depth used with it */
	uint32_t age;            /* vsyncs since it mattered */
	pgs_ups_store *store;
	int done;                /* shown or copied: what is drawn next is another frame */
	/* a copy into it, as far as it got */
	uint32_t copy_from;
	const pgs_ups_store *copy_store;
	float copy_area;
	float copy_scale_x, copy_scale_y, copy_offset_x, copy_offset_y;
} pgs_ups_buffer;

/* What a primitive drawn under a state is */
typedef struct pgs_ups_decision
{
	pgs_ups_buffer *buffer;  /* kept there */
	pgs_ups_buffer *jitter;  /* moved as what is drawn there */
	uint32_t flags;
	uint32_t key;
	uint32_t texture_page;   /* the page of a frame buffer a sprite may copy, or PGS_UPS_NONE */
	int keyed;               /* textured: told apart by its coordinates */
	int perspective;
	int whole_blend;         /* blended, with no depth test: not kept where it covers the picture */
	float z_scale;
	float area;              /* the scissor's */
} pgs_ups_decision;

struct pgs_upscaler
{
	pgs_ups_buffer buffers[PGS_UPS_BUFFERS];
	pgs_ups_store stores[PGS_UPS_STORES];
	pgs_ups_prim *pool;

	pgs_upscaler_state state;
	pgs_ups_decision decision;
	int decided;

	uint32_t scale_x_log2, scale_y_log2, phases;
	uint32_t jitter_index;
	uint32_t serial;
	int reset_pending;

	/* the frame shown before, and the one being shown, which is the one
	 * before when it is done */
	pgs_ups_prev *prev, *cur;
	uint32_t num_prev;
	uint32_t shown_serial;
	uint32_t *key_heads, *state_heads;
};

pgs_upscaler *pgs_upscaler_new(void)
{
	unsigned i;
	pgs_upscaler *u = (pgs_upscaler *)calloc(1, sizeof(*u));
	if (!u)
		return NULL;
	u->pool = (pgs_ups_prim *)malloc((size_t)PGS_UPS_STORES * PGS_UPS_MAX_PRIMS * sizeof(*u->pool));
	u->prev = (pgs_ups_prev *)malloc((size_t)PGS_UPS_MAX_PRIMS * sizeof(*u->prev));
	u->cur = (pgs_ups_prev *)malloc((size_t)PGS_UPS_MAX_PRIMS * sizeof(*u->cur));
	u->key_heads = (uint32_t *)malloc(2u * PGS_UPS_BUCKETS * sizeof(*u->key_heads));
	if (!u->pool || !u->prev || !u->cur || !u->key_heads)
	{
		pgs_upscaler_free(u);
		return NULL;
	}
	u->state_heads = u->key_heads + PGS_UPS_BUCKETS;
	for (i = 0; i < PGS_UPS_STORES; i++)
		u->stores[i].prims = u->pool + (size_t)i * PGS_UPS_MAX_PRIMS;
	u->phases = 8;
	u->reset_pending = 1;
	return u;
}

void pgs_upscaler_free(pgs_upscaler *u)
{
	if (!u)
		return;
	free(u->pool);
	free(u->prev);
	free(u->cur);
	free(u->key_heads);
	free(u);
}

void pgs_upscaler_configure(pgs_upscaler *u, uint32_t scale_x_log2, uint32_t scale_y_log2, uint32_t phases)
{
	u->scale_x_log2 = scale_x_log2;
	u->scale_y_log2 = scale_y_log2;
	u->phases = phases ? phases : 1;
}

static void pgs_ups_drop(pgs_ups_store *s)
{
	while (s && --s->refs == 0)
	{
		pgs_ups_store *parent = s->parent;
		s->parent = NULL;
		s = parent;
	}
}

void pgs_upscaler_reset(pgs_upscaler *u)
{
	unsigned i;
	for (i = 0; i < PGS_UPS_BUFFERS; i++)
	{
		pgs_ups_drop(u->buffers[i].store);
		u->buffers[i].store = NULL;
		u->buffers[i].copy_store = NULL;
		u->buffers[i].copy_area = 0.0f;
	}
	u->num_prev = 0;
	u->shown_serial = 0;
	u->reset_pending = 1;
	u->decided = 0;
}

/* --- what is followed ---------------------------------------------------------- */

static pgs_ups_buffer *pgs_ups_find(pgs_upscaler *u, uint32_t fbp)
{
	unsigned i;
	for (i = 0; i < PGS_UPS_BUFFERS; i++)
		if (u->buffers[i].used && u->buffers[i].fbp == fbp)
			return &u->buffers[i];
	return NULL;
}

/* @fbp is shown, or copied into what is: followed from here on */
static pgs_ups_buffer *pgs_ups_follow(pgs_upscaler *u, uint32_t fbp)
{
	unsigned i;
	pgs_ups_buffer *b = pgs_ups_find(u, fbp);
	if (!b)
	{
		/* a free one, else the one that mattered longest ago */
		for (i = 0; i < PGS_UPS_BUFFERS; i++)
		{
			pgs_ups_buffer *c = &u->buffers[i];
			if (!c->used)
			{
				b = c;
				break;
			}
			if (!b || c->age > b->age)
				b = c;
		}
		pgs_ups_drop(b->store);
		memset(b, 0, sizeof(*b));
		b->used = 1;
		b->fbp = fbp;
		b->zbp = PGS_UPS_NONE;
		u->decided = 0;
	}
	b->age = 0;
	return b;
}

/* The frame being drawn into @b, begun if there is none; NULL without a
 * store free */
static pgs_ups_store *pgs_ups_frame(pgs_upscaler *u, pgs_ups_buffer *b)
{
	unsigned i;
	if (b->store && !b->done)
		return b->store;
	pgs_ups_drop(b->store);
	b->store = NULL;
	for (i = 0; i < PGS_UPS_STORES; i++)
		if (!u->stores[i].refs)
		{
			pgs_ups_store *s = &u->stores[i];
			s->count = 0;
			s->refs = 1;
			s->parent = NULL;
			s->jitter_x = s->jitter_y = 0;
			s->jittered = 0;
			if (!++u->serial)
				u->serial = 1;
			s->serial = u->serial;
			b->store = s;
			b->done = 0;
			b->copy_store = NULL;
			b->copy_area = 0.0f;
			return s;
		}
	return NULL;
}

/* Halton (2, 3), the sequence DLSS's own samples use, in [-0.5, 0.5) */
static float pgs_ups_halton(uint32_t index, uint32_t base)
{
	float r = 0.0f, f = 1.0f;
	for (index++; index; index /= base)
	{
		f /= (float)base;
		r += f * (float)(index % base);
	}
	return r - 0.5f;
}

/* Half a pixel of a grid of 2^@scale_log2, at most, in whole 1/16 pixels */
static int32_t pgs_ups_jitter(uint32_t index, uint32_t base, uint32_t scale_log2)
{
	const float j = pgs_ups_halton(index, base) * (float)(16 >> scale_log2);
	return j < 0.0f ? -(int32_t)(0.5f - j) : (int32_t)(j + 0.5f);
}

static void pgs_ups_take_jitter(pgs_upscaler *u, pgs_ups_store *s)
{
	const uint32_t j = u->jitter_index++ % u->phases;
	s->jitter_x = pgs_ups_jitter(j, 2, u->scale_x_log2);
	s->jitter_y = pgs_ups_jitter(j, 3, u->scale_y_log2);
	s->jittered = 1;
}

/* --- a primitive ----------------------------------------------------------------- */

static uint32_t pgs_ups_mix(uint32_t h, uint32_t w)
{
	h ^= w;
	h *= 0x9e3779b1u;
	return h ^ (h >> 15);
}

/* The registers' fields */
#define PGS_UPS_FBP(r)    ((uint32_t)(r) & 511u)
#define PGS_UPS_FBMSK(r)  ((uint32_t)((r) >> 32))
#define PGS_UPS_ZPSM(r)   ((uint32_t)((r) >> 24) & 15u)
#define PGS_UPS_ZMSK(r)   ((uint32_t)((r) >> 32) & 1u)
#define PGS_UPS_ZTE(r)    ((uint32_t)((r) >> 16) & 1u)
#define PGS_UPS_ZTST(r)   ((uint32_t)((r) >> 17) & 3u)
#define PGS_UPS_PRIM_TME  (1u << 4)
#define PGS_UPS_PRIM_ABE  (1u << 6)
#define PGS_UPS_PRIM_FST  (1u << 8)

/* What primitives under the state in @u are (worked out once a state) */
static void pgs_ups_decide(pgs_upscaler *u)
{
	const pgs_upscaler_state *s = &u->state;
	pgs_ups_decision *d = &u->decision;
	const uint32_t fbp = PGS_UPS_FBP(s->frame);
	const uint32_t zbp = PGS_UPS_FBP(s->zbuf);
	const uint32_t ztst = PGS_UPS_ZTST(s->test);
	const int tests = PGS_UPS_ZTE(s->test) && ztst >= 2;
	const int writes = PGS_UPS_ZTE(s->test) && ztst != 0 && !PGS_UPS_ZMSK(s->zbuf);
	const int textured = (s->prim & PGS_UPS_PRIM_TME) != 0;
	const uint32_t tex_psm = (uint32_t)(s->tex0 >> 20) & 63u;
	const uint32_t tbp = (uint32_t)s->tex0 & 0x3fffu;
	const uint32_t zpsm = PGS_UPS_ZPSM(s->zbuf);
	/* Cs whatever the alpha: A and B the same, D Cs */
	const int blends = (s->prim & PGS_UPS_PRIM_ABE) &&
	                   !((s->alpha & 3u) == ((s->alpha >> 2) & 3u) && ((s->alpha >> 6) & 3u) == 0);
	const uint32_t sx0 = (uint32_t)s->scissor & 2047u, sx1 = (uint32_t)(s->scissor >> 16) & 2047u;
	const uint32_t sy0 = (uint32_t)(s->scissor >> 32) & 2047u, sy1 = (uint32_t)(s->scissor >> 48) & 2047u;
	int reads_frame = 0;
	unsigned i;

	u->decided = 1;
	memset(d, 0, sizeof(*d));
	d->texture_page = PGS_UPS_NONE;
	d->buffer = pgs_ups_find(u, fbp);
	d->area = (sx1 >= sx0 && sy1 >= sy0) ? (float)(sx1 - sx0 + 1) * (float)(sy1 - sy0 + 1) : 0.0f;

	/* (a colour format that starts on a page: maybe a frame buffer) */
	if (textured && (tex_psm <= 2 || tex_psm == 10) && !(tbp & 31u))
	{
		reads_frame = pgs_ups_find(u, tbp >> 5) != NULL;
		if (d->buffer && (tbp >> 5) != fbp && !blends && !(PGS_UPS_FBMSK(s->frame) & 0xffffffu))
			d->texture_page = tbp >> 5;
	}

	if (d->buffer)
	{
		if (tests || writes)
			d->buffer->zbp = zbp;
		d->jitter = d->buffer;
	}
	else if (tests || writes)
		for (i = 0; i < PGS_UPS_BUFFERS; i++)
			if (u->buffers[i].used && u->buffers[i].store && !u->buffers[i].done && u->buffers[i].store->jittered &&
			    u->buffers[i].zbp == zbp)
				d->jitter = &u->buffers[i];

	/* What draws the picture again, over itself or from a copy, has the
	 * jitter and the motion of what it draws */
	if (reads_frame && !tests)
	{
		d->jitter = NULL;
		d->buffer = d->texture_page != PGS_UPS_NONE ? d->buffer : NULL;
	}

	if (writes)
		d->flags |= PGS_UPSCALER_TRI_DEPTH_WRITE;
	if (tests)
		d->flags |= PGS_UPSCALER_TRI_DEPTH_TEST;
	if ((PGS_UPS_FBMSK(s->frame) & 0xffffffu) != 0xffffffu)
		d->flags |= PGS_UPSCALER_TRI_MOTION;
	if (blends && tests && !writes)
		d->flags |= PGS_UPSCALER_TRI_TRANSLUCENT;
	d->whole_blend = blends && !tests && !writes;
	d->keyed = textured;
	d->perspective = textured && !(s->prim & PGS_UPS_PRIM_FST);
	d->z_scale = (zpsm & 7u) == 0 ? 1.0f / 4294967296.0f : (zpsm & 7u) == 1 ? 1.0f / 16777216.0f : 1.0f / 65536.0f;

	d->key = pgs_ups_mix(0x811c9dc5u, s->prim & 0x7ffu);
	if (textured)
	{
		d->key = pgs_ups_mix(d->key, (uint32_t)s->tex0);
		d->key = pgs_ups_mix(d->key, (uint32_t)(s->tex0 >> 32) & 31u);
	}
	d->key = pgs_ups_mix(d->key, (uint32_t)s->alpha & 0xffu);
	d->key = pgs_ups_mix(d->key, (uint32_t)(s->test >> 16) & 7u);
	d->key = pgs_ups_mix(d->key, PGS_UPS_ZMSK(s->zbuf));
}

/* A texture coordinate as what tells primitives apart: to a quarter
 * texel, its rounding away from the values models use */
static uint32_t pgs_ups_coordinate(float t)
{
	if (!(t > -16384.0f && t < 16384.0f))
		return 0;
	return (uint32_t)(t * 4.0f + 65536.6f);
}

static float pgs_ups_abs(float v)
{
	return v < 0.0f ? -v : v;
}

/* How far a copy that puts texture coordinate @t at @x moves what it
 * copies, once scaled by @scale. A pixel is its texel's middle: a copy
 * pixel for pixel has its coordinates there or on the texel's corner,
 * and moves nothing either way. */
static float pgs_ups_copy_offset(float x, float t, float scale)
{
	const float offset = x - scale * t;
	if (scale > 0.999f && scale < 1.001f)
		return (float)(int32_t)(offset + 4096.5f) - 4096.0f;
	return offset + 0.5f * scale;
}

/* A sprite that copies @page's picture into @b, or a part of it: 1 when
 * it is one. Once most of @b is covered it shows what @page does. */
static int pgs_ups_copy(pgs_upscaler *u, pgs_ups_buffer *b, const pgs_upscaler_vertex *v)
{
	const uint32_t page = u->decision.texture_page;
	const float w = pgs_ups_abs((float)(v[1].x - v[0].x)) / 16.0f, h = pgs_ups_abs((float)(v[1].y - v[0].y)) / 16.0f;
	const float du = v[1].u - v[0].u, dv = v[1].v - v[0].v;
	pgs_ups_buffer *from = pgs_ups_find(u, page);
	pgs_ups_store *source = from ? from->store : NULL;
	pgs_ups_store *into;

	if (pgs_ups_abs(du) < 1.0f || pgs_ups_abs(dv) < 1.0f)
		return from != NULL;
	/* (the rest of a copy that was taken) */
	if (source && b->store && !b->done && b->store->parent == source)
		return 1;
	if (b->copy_from != page || b->copy_store != source)
	{
		b->copy_from = page;
		b->copy_store = source;
		b->copy_area = 0.0f;
		b->copy_scale_x = (float)(v[1].x - v[0].x) / 16.0f / du;
		b->copy_scale_y = (float)(v[1].y - v[0].y) / 16.0f / dv;
		b->copy_offset_x = pgs_ups_copy_offset((float)v[0].x / 16.0f, v[0].u, b->copy_scale_x);
		b->copy_offset_y = pgs_ups_copy_offset((float)v[0].y / 16.0f, v[0].v, b->copy_scale_y);
	}
	b->copy_area += w * h;
	if (b->copy_area * 2.0f < u->decision.area)
		return from != NULL;
	if (!from)
	{
		/* followed from the next frame on (a picture out of the game's
		 * files is as well, and then has nothing drawn in it) */
		pgs_ups_follow(u, page);
		b->copy_area = 0.0f;
		return 0;
	}
	from->age = 0;
	if (!source || (!source->count && !source->parent))
		return 1;
	into = pgs_ups_frame(u, b);
	if (!into)
		return 1;
	/* what was there is under the copy */
	pgs_ups_drop(into->parent);
	into->count = 0;
	into->parent = source;
	source->refs++;
	into->parent_count = source->count;
	into->scale_x = b->copy_scale_x;
	into->scale_y = b->copy_scale_y;
	into->offset_x = b->copy_offset_x;
	into->offset_y = b->copy_offset_y;
	into->jitter_x = (int32_t)((float)source->jitter_x * b->copy_scale_x);
	into->jitter_y = (int32_t)((float)source->jitter_y * b->copy_scale_y);
	into->jittered = source->jittered;
	b->copy_store = source;
	from->done = 1;
	u->decided = 0;
	return 1;
}

void pgs_upscaler_draw(pgs_upscaler *u, const pgs_upscaler_state *state, const pgs_upscaler_vertex *v,
	unsigned kind, int32_t *jitter)
{
	const pgs_ups_decision *d = &u->decision;
	const unsigned n = kind == PGS_UPSCALER_TRIANGLE ? 3u : 2u;
	pgs_ups_store *store;
	pgs_ups_prim *p;
	uint32_t key;
	unsigned i;

	jitter[0] = jitter[1] = 0;
	if (!u->decided || state->prim != u->state.prim || state->tex0 != u->state.tex0 ||
	    state->frame != u->state.frame || state->alpha != u->state.alpha || state->test != u->state.test ||
	    state->zbuf != u->state.zbuf || state->scissor != u->state.scissor)
	{
		u->state = *state;
		pgs_ups_decide(u);
	}

	if (kind != PGS_UPSCALER_SPRITE && d->jitter)
	{
		store = d->jitter == d->buffer ? pgs_ups_frame(u, d->jitter) : d->jitter->store;
		if (store)
		{
			if (!store->jittered)
				pgs_ups_take_jitter(u, store);
			jitter[0] = store->jitter_x;
			jitter[1] = store->jitter_y;
		}
	}
	if (!d->buffer || kind == PGS_UPSCALER_LINE)
		return;
	if (d->texture_page != PGS_UPS_NONE)
	{
		if (kind == PGS_UPSCALER_SPRITE)
		{
			if (pgs_ups_copy(u, d->buffer, v))
				return;
		}
		else if (!d->jitter)
			return;
	}
	store = pgs_ups_frame(u, d->buffer);
	if (!store || store->count >= PGS_UPS_MAX_PRIMS)
		return;

	p = &store->prims[store->count];
	p->flags = d->flags;
	if (kind == PGS_UPSCALER_SPRITE)
	{
		const float area = pgs_ups_abs((float)(v[1].x - v[0].x)) * pgs_ups_abs((float)(v[1].y - v[0].y)) / 256.0f;
		if (d->whole_blend && area * 2.0f > d->area)
			return;
		if ((d->flags & (PGS_UPSCALER_TRI_DEPTH_WRITE | PGS_UPSCALER_TRI_DEPTH_TEST)) == PGS_UPSCALER_TRI_DEPTH_WRITE &&
		    v[1].z == 0)
		{
			p->flags = PGS_UPS_DEPTH_CLEAR;
			p->q[0] = d->area > 0.0f ? area / d->area : 1.0f;
			store->count++;
			return;
		}
		p->flags |= PGS_UPS_SPRITE;
	}
	else if (d->whole_blend && !d->keyed)
		return;
	else if (d->perspective)
		p->flags |= PGS_UPS_PERSPECTIVE;

	key = d->key;
	for (i = 0; i < n; i++)
	{
		p->x[i] = (float)v[i].x * (1.0f / 16.0f);
		p->y[i] = (float)v[i].y * (1.0f / 16.0f);
		p->z[i] = (float)v[i].z * d->z_scale;
		p->q[i] = v[i].q;
		if (d->keyed)
		{
			key = pgs_ups_mix(key, pgs_ups_coordinate(v[i].u));
			key = pgs_ups_mix(key, pgs_ups_coordinate(v[i].v));
		}
	}
	if (n == 2)
	{
		/* (flat: the second corner's) */
		p->z[0] = p->z[2] = p->z[1];
		p->x[2] = p->x[0];
		p->y[2] = p->y[1];
		p->q[2] = 1.0f;
	}
	p->key = key;
	p->state = d->key;
	store->count++;
}

/* --- a frame shown ------------------------------------------------------------------ */

typedef struct pgs_ups_xform
{
	float sx, sy, ox, oy;
} pgs_ups_xform;

/* How far @p is from @q, the farther of it on each corner squared;
 * negative when it is too far to be the same */
static float pgs_ups_distance(const pgs_ups_prev *q, const pgs_ups_prev *p, float move_x, float move_y,
	const float *far_xy)
{
	float sum = 0.0f;
	unsigned i;
	for (i = 0; i < 3; i++)
	{
		const float dx = p->x[i] - q->x[i], dy = p->y[i] - q->y[i];
		if (!(pgs_ups_abs(dx) < far_xy[0]) || !(pgs_ups_abs(dy) < far_xy[1]))
			return -1.0f;
		sum += (dx - move_x) * (dx - move_x) + (dy - move_y) * (dy - move_y);
	}
	return sum;
}

/* Whether @p has about @q's shape: a quarter of an edge and two pixels */
static int pgs_ups_same_shape(const pgs_ups_prev *q, const pgs_ups_prev *p)
{
	unsigned i;
	for (i = 1; i < 3; i++)
	{
		const float ex = p->x[i] - p->x[0], ey = p->y[i] - p->y[0];
		const float fx = q->x[i] - q->x[0], fy = q->y[i] - q->y[0];
		const float room = 2.0f + 0.25f * (pgs_ups_abs(ex) + pgs_ups_abs(ey));
		if (pgs_ups_abs(ex - fx) > room || pgs_ups_abs(ey - fy) > room)
			return 0;
	}
	return 1;
}

/* The nearest to @p of the primitives of the frame before in the bucket
 * @link heads that are its by @by_state: those of its state and shape,
 * else those with its texture coordinates. Those claimed leave the
 * bucket as they are met, and only so many of the rest are looked at: a
 * mesh of one state is thousands, and each of its primitives asks. */
static uint32_t pgs_ups_nearest(pgs_upscaler *u, const pgs_ups_prev *p, uint32_t *link, int by_state, float move_x,
	float move_y, const float *far_xy)
{
	uint32_t best = PGS_UPS_NONE, looked = 0, steps = 0;
	float best_distance = 0.0f;
	while (*link != PGS_UPS_NONE && looked < PGS_UPS_CANDIDATES && steps < PGS_UPS_STEPS)
	{
		const uint32_t i = *link;
		pgs_ups_prev *q = &u->prev[i];
		uint32_t *next = by_state ? &q->next_state : &q->next_key;
		float distance;
		if (q->claimed)
		{
			*link = *next;
			continue;
		}
		link = next;
		steps++;
		if (q->state != p->state || (by_state ? !pgs_ups_same_shape(q, p) : q->key != p->key))
			continue;
		looked++;
		distance = pgs_ups_distance(q, p, move_x, move_y, far_xy);
		if (distance >= 0.0f && (best == PGS_UPS_NONE || distance < best_distance))
		{
			best = i;
			best_distance = distance;
		}
	}
	return best;
}

/* The one of the frame before that @p is where a mesh is drawn in the
 * same order again: the one after the @last match, moved about as that
 * was, or without one the first of its state left. PGS_UPS_NONE: it is
 * not that one. */
static uint32_t pgs_ups_in_order(pgs_upscaler *u, const pgs_ups_prev *p, uint32_t last, float move_x, float move_y,
	const float *far_xy)
{
	/* (three corners, each off by a sixteenth of the farthest) */
	const float room = (far_xy[0] * far_xy[0] + far_xy[1] * far_xy[1]) * (3.0f / 256.0f);
	const pgs_ups_prev *q;
	uint32_t *head = &u->state_heads[p->state & (PGS_UPS_BUCKETS - 1)];
	uint32_t i = last + 1;
	float distance;
	if (last == PGS_UPS_NONE)
	{
		while (*head != PGS_UPS_NONE && u->prev[*head].claimed)
			*head = u->prev[*head].next_state;
		i = *head;
		move_x = move_y = 0.0f;
	}
	if (i >= u->num_prev)
		return PGS_UPS_NONE;
	q = &u->prev[i];
	if (q->state != p->state || q->claimed || !pgs_ups_same_shape(q, p))
		return PGS_UPS_NONE;
	distance = pgs_ups_distance(q, p, move_x, move_y, far_xy);
	return distance >= 0.0f && distance < room ? i : PGS_UPS_NONE;
}

/* The primitive of the frame before with @p's texture coordinates
 * (PGS_UPS_NONE: none): the one after the @last match when it is, else
 * the nearest of them */
static uint32_t pgs_ups_match(pgs_upscaler *u, const pgs_ups_prev *p, uint32_t last, float move_x, float move_y,
	const float *far_xy)
{
	const uint32_t next = last + 1;
	if (last != PGS_UPS_NONE && next < u->num_prev && u->prev[next].key == p->key && u->prev[next].state == p->state &&
	    !u->prev[next].claimed && pgs_ups_distance(&u->prev[next], p, 0.0f, 0.0f, far_xy) >= 0.0f)
		return next;
	return pgs_ups_nearest(u, p, &u->key_heads[p->key & (PGS_UPS_BUCKETS - 1)], 0, move_x, move_y, far_xy);
}

/* @cur the frame before, for the next */
static void pgs_ups_keep(pgs_upscaler *u, uint32_t count)
{
	pgs_ups_prev *kept = u->cur;
	uint32_t i;
	u->cur = u->prev;
	u->prev = kept;
	u->num_prev = count;
	memset(u->key_heads, 0xff, 2u * PGS_UPS_BUCKETS * sizeof(*u->key_heads));
	for (i = count; i-- > 0;)
	{
		uint32_t *key = &u->key_heads[kept[i].key & (PGS_UPS_BUCKETS - 1)];
		uint32_t *state = &u->state_heads[kept[i].state & (PGS_UPS_BUCKETS - 1)];
		kept[i].next_key = *key;
		kept[i].next_state = *state;
		kept[i].claimed = 0;
		*key = *state = i;
	}
}

/* The stores of a frame, what was copied under what was drawn over it:
 * how many, the first the lowest */
static unsigned pgs_ups_chain(const pgs_ups_store *s, const pgs_upscaler_map *map, const pgs_ups_store **chain,
	uint32_t *counts, pgs_ups_xform *xforms)
{
	const pgs_ups_store *list[PGS_UPS_STORES];
	uint32_t list_counts[PGS_UPS_STORES];
	pgs_ups_xform list_xforms[PGS_UPS_STORES], x;
	uint32_t count = s->count;
	unsigned n = 0, i;
	x.sx = map->scale_x;
	x.sy = map->scale_y;
	x.ox = map->offset_x;
	x.oy = map->offset_y;
	while (s && n < PGS_UPS_STORES)
	{
		list[n] = s;
		list_counts[n] = count < s->count ? count : s->count;
		list_xforms[n++] = x;
		x.ox += x.sx * s->offset_x;
		x.oy += x.sy * s->offset_y;
		x.sx *= s->scale_x;
		x.sy *= s->scale_y;
		count = s->parent_count;
		s = s->parent;
	}
	for (i = 0; i < n; i++)
	{
		chain[i] = list[n - 1 - i];
		counts[i] = list_counts[n - 1 - i];
		xforms[i] = list_xforms[n - 1 - i];
	}
	return n;
}

/* How many times the depth is cleared after something was drawn with it:
 * what is drawn after a clear is in front (a weapon, a cockpit) */
static uint32_t pgs_ups_layers(const pgs_ups_store *const *chain, const uint32_t *counts, unsigned stores)
{
	uint32_t layers = 1, i;
	unsigned s;
	int drawn = 0;
	float cleared = 0.0f;
	for (s = 0; s < stores; s++)
		for (i = 0; i < counts[s]; i++)
		{
			const pgs_ups_prim *p = &chain[s]->prims[i];
			if (p->flags & PGS_UPS_DEPTH_CLEAR)
			{
				cleared += p->q[0];
				if (cleared >= 0.75f && drawn)
				{
					layers++;
					drawn = 0;
				}
			}
			else
			{
				cleared = 0.0f;
				if (p->flags & PGS_UPSCALER_TRI_DEPTH_WRITE)
					drawn = 1;
			}
		}
	return layers;
}

/* One more triangle of the pass, unless it is outside the picture */
static void pgs_ups_emit(pgs_upscaler_triangle *out, const pgs_upscaler_map *map, const float *x, const float *y,
	const float *z, const float *px, const float *py, const float *w, float jitter_x, float jitter_y, uint32_t flags,
	pgs_upscaler_frame *frame)
{
	float x0 = x[0], x1 = x[0], y0 = y[0], y1 = y[0];
	unsigned i;
	for (i = 1; i < 3; i++)
	{
		if (x[i] < x0) x0 = x[i];
		if (x[i] > x1) x1 = x[i];
		if (y[i] < y0) y0 = y[i];
		if (y[i] > y1) y1 = y[i];
	}
	if (!(x1 > -1.0f && y1 > -1.0f && x0 < (float)map->width + 1.0f && y0 < (float)map->height + 1.0f))
		return;
	out += frame->triangles;
	for (i = 0; i < 3; i++)
	{
		out->pos[i][0] = x[i] + jitter_x;
		out->pos[i][1] = y[i] + jitter_y;
		out->pos[i][2] = z[i];
	}
	for (i = 0; i < 3; i++)
	{
		/* (the pass takes the frame's jitter back out of every pixel: put
		 * in here for what was not moved by it) */
		out->prev[i][0] = (px[i] + jitter_x - frame->jitter_x) * w[i];
		out->prev[i][1] = (py[i] + jitter_y - frame->jitter_y) * w[i];
		out->prev[i][2] = w[i];
	}
	out->flags = flags;
	out->pad = 0;
	frame->triangles++;
	frame->depth_writes += flags & PGS_UPSCALER_TRI_DEPTH_WRITE;
	frame->translucent += (flags & PGS_UPSCALER_TRI_TRANSLUCENT) != 0;
}

/* The mean of how far the corners of @c are from @q's */
static void pgs_ups_move(const pgs_ups_prev *c, const pgs_ups_prev *q, float *move_x, float *move_y)
{
	*move_x = (c->x[0] + c->x[1] + c->x[2] - q->x[0] - q->x[1] - q->x[2]) * (1.0f / 3.0f);
	*move_y = (c->y[0] + c->y[1] + c->y[2] - q->y[0] - q->y[1] - q->y[2]) * (1.0f / 3.0f);
}

/* The frame's primitives where they are in the picture (@u->cur), and in
 * each's claimed the one of the frame before with its texture
 * coordinates; how many there are */
static uint32_t pgs_ups_place(pgs_upscaler *u, const pgs_ups_store *const *chain, const uint32_t *counts,
	const pgs_ups_xform *xforms, unsigned stores, int still, const float *far_xy)
{
	uint32_t count = 0, last = PGS_UPS_NONE, i;
	float move_x = 0.0f, move_y = 0.0f;
	unsigned s, k;
	for (s = 0; s < stores; s++)
	{
		const pgs_ups_xform *x = &xforms[s];
		for (i = 0; i < counts[s] && count < PGS_UPS_MAX_PRIMS; i++)
		{
			const pgs_ups_prim *p = &chain[s]->prims[i];
			pgs_ups_prev *c = &u->cur[count];
			if (p->flags & PGS_UPS_DEPTH_CLEAR)
				continue;
			for (k = 0; k < 3; k++)
			{
				/* (a pixel is sampled at its corner, the pass at its middle) */
				c->x[k] = p->x[k] * x->sx + x->ox + 0.5f;
				c->y[k] = p->y[k] * x->sy + x->oy + 0.5f;
				c->q[k] = p->q[k];
			}
			c->key = p->key;
			c->state = p->state;
			c->claimed = PGS_UPS_NONE;
			if (!still && u->num_prev)
			{
				c->claimed = pgs_ups_match(u, c, last, move_x, move_y, far_xy);
				if (c->claimed != PGS_UPS_NONE)
				{
					last = c->claimed;
					u->prev[last].claimed = 1;
					pgs_ups_move(c, &u->prev[last], &move_x, &move_y);
				}
			}
			count++;
		}
	}
	return count;
}

static void pgs_ups_build(pgs_upscaler *u, const pgs_ups_store *shown, const pgs_upscaler_map *map,
	pgs_upscaler_triangle *out, pgs_upscaler_frame *frame)
{
	const pgs_ups_store *chain[PGS_UPS_STORES];
	uint32_t counts[PGS_UPS_STORES];
	pgs_ups_xform xforms[PGS_UPS_STORES];
	const unsigned stores = pgs_ups_chain(shown, map, chain, counts, xforms);
	const uint32_t layers = pgs_ups_layers(chain, counts, stores);
	const uint32_t most = layers < PGS_UPS_MAX_LAYERS ? layers : PGS_UPS_MAX_LAYERS;
	const float layer_scale = 1.0f / (float)most;
	const int still = shown->serial == u->shown_serial;
	float far_xy[2], move_x = 0.0f, move_y = 0.0f, cleared = 0.0f;
	uint32_t num_cur, at = 0, ahead = 0, last = PGS_UPS_NONE, last_state = 0, layer = 0, i;
	/* whether there is a primitive before to go by, and whether it was
	 * matched by its texture coordinates */
	int moved = 0, by_key = 0, drawn = 0;
	unsigned s, k;

	far_xy[0] = PGS_UPS_FAR * map->scale_x;
	far_xy[1] = PGS_UPS_FAR * map->scale_y;
	num_cur = pgs_ups_place(u, chain, counts, xforms, stores, still, far_xy);
	/* (what was drawn over a copy has the copy's) */
	for (s = 0; s < stores; s++)
		if (chain[s]->jittered)
		{
			frame->jitter_x = (float)chain[s]->jitter_x / 16.0f * xforms[s].sx;
			frame->jitter_y = (float)chain[s]->jitter_y / 16.0f * xforms[s].sy;
			break;
		}

	for (s = 0; s < stores; s++)
	{
		const pgs_ups_xform *x = &xforms[s];
		const float jx = (float)chain[s]->jitter_x / 16.0f * x->sx, jy = (float)chain[s]->jitter_y / 16.0f * x->sy;
		for (i = 0; i < counts[s]; i++)
		{
			const pgs_ups_prim *p = &chain[s]->prims[i];
			const pgs_ups_prev *c, *q = NULL;
			float z[3], px[3], py[3], w[3];
			uint32_t flags = p->flags & 15u;
			int neighbour = 0;

			if (p->flags & PGS_UPS_DEPTH_CLEAR)
			{
				cleared += p->q[0];
				if (cleared >= 0.75f && drawn)
				{
					layer++;
					drawn = 0;
				}
				continue;
			}
			cleared = 0.0f;
			if (flags & PGS_UPSCALER_TRI_DEPTH_WRITE)
				drawn = 1;
			if (at >= num_cur || frame->triangles + 2 > PGS_UPSCALER_MAX_TRIANGLES)
				break;
			c = &u->cur[at++];

			if (c->claimed != PGS_UPS_NONE)
			{
				q = &u->prev[c->claimed];
				by_key = 1;
			}
			else if (!still && u->num_prev)
			{
				/* New here, uncovered or cut at the screen's edge maybe: it
				 * moved as what was drawn before it. Where that was not told
				 * by its texture coordinates either they change (water, an
				 * animation), and the nearest of its state and shape is it. */
				neighbour = moved && c->state == last_state && by_key && !(p->flags & PGS_UPS_SPRITE);
				if (!neighbour && !(p->flags & PGS_UPS_SPRITE))
				{
					/* (or as what is drawn next, the first of its state) */
					if (ahead < at)
						ahead = at;
					while (ahead < num_cur && u->cur[ahead].claimed == PGS_UPS_NONE && u->cur[ahead].state == c->state)
						ahead++;
					if (ahead < num_cur && u->cur[ahead].state == c->state)
					{
						pgs_ups_move(&u->cur[ahead], &u->prev[u->cur[ahead].claimed], &move_x, &move_y);
						last_state = c->state;
						neighbour = moved = by_key = 1;
					}
				}
				/* Two glyphs at different atlas coordinates can have the
				 * same state and shape. A newly drawn sprite has no
				 * reliable previous colour at another glyph's position. */
				if (!neighbour && (p->flags & PGS_UPS_SPRITE))
				{
					if (flags & PGS_UPSCALER_TRI_MOTION)
						flags |= PGS_UPSCALER_TRI_TRANSLUCENT;
				}
				else if (!neighbour)
				{
					uint32_t match = pgs_ups_in_order(u, c, moved && last_state == c->state ? last : PGS_UPS_NONE,
					                                  move_x, move_y, far_xy);
					if (match == PGS_UPS_NONE)
						match = pgs_ups_nearest(u, c, &u->state_heads[c->state & (PGS_UPS_BUCKETS - 1)], 1, 0.0f, 0.0f,
						                        far_xy);
					if (match != PGS_UPS_NONE)
					{
						q = &u->prev[match];
						u->prev[match].claimed = 1;
						by_key = 0;
					}
				}
			}
			if (q)
			{
				moved = 1;
				last = (uint32_t)(q - u->prev);
				last_state = c->state;
				pgs_ups_move(c, q, &move_x, &move_y);
			}
			for (k = 0; k < 3; k++)
			{
				px[k] = q ? q->x[k] : neighbour ? c->x[k] - move_x : c->x[k];
				py[k] = q ? q->y[k] : neighbour ? c->y[k] - move_y : c->y[k];
				z[k] = (p->z[k] + (float)(layer < most ? layer : most - 1)) * layer_scale;
				w[k] = 1.0f;
			}
			if (q && (p->flags & PGS_UPS_PERSPECTIVE))
			{
				/* A corner's share of a point of the surface is its share of
				 * the pixel times its Q (over them all), and where the
				 * point was, that over what Q the corner had then */
				float ratio[3];
				int fits = 1;
				for (k = 0; k < 3; k++)
				{
					ratio[k] = p->q[k] > 0.0f && q->q[k] > 0.0f ? p->q[k] / q->q[k] : 0.0f;
					if (!(ratio[k] > 1.0f / 256.0f && ratio[k] < 256.0f))
						fits = 0;
				}
				if (fits)
					memcpy(w, ratio, sizeof(w));
			}
			if (!q && !neighbour && (flags & PGS_UPSCALER_TRI_TRANSLUCENT))
				flags &= ~PGS_UPSCALER_TRI_MOTION;
			if (!flags)
				continue;

			if (p->flags & PGS_UPS_SPRITE)
			{
				/* corners 0 and 1, and the two between */
				static const uint8_t xs[2][3] = { { 0, 1, 0 }, { 1, 1, 0 } }, ys[2][3] = { { 0, 0, 1 }, { 0, 1, 1 } };
				unsigned t;
				for (t = 0; t < 2; t++)
				{
					float tx[3], ty[3], tpx[3], tpy[3];
					for (k = 0; k < 3; k++)
					{
						tx[k] = c->x[xs[t][k]];
						ty[k] = c->y[ys[t][k]];
						tpx[k] = px[xs[t][k]];
						tpy[k] = py[ys[t][k]];
					}
					pgs_ups_emit(out, map, tx, ty, z, tpx, tpy, w, 0.0f, 0.0f, flags, frame);
				}
			}
			else
				pgs_ups_emit(out, map, c->x, c->y, z, px, py, w, jx, jy, flags, frame);
		}
	}
	if (!still)
	{
		pgs_ups_keep(u, num_cur);
		u->shown_serial = shown->serial;
	}
}

int pgs_upscaler_show(pgs_upscaler *u, const pgs_upscaler_map *maps, unsigned count, pgs_upscaler_triangle *out,
	pgs_upscaler_frame *frame)
{
	unsigned i;
	int shown = 0;
	memset(frame, 0, sizeof(*frame));
	for (i = 0; i < PGS_UPS_BUFFERS; i++)
		if (u->buffers[i].used && ++u->buffers[i].age > PGS_UPS_KEEP)
		{
			pgs_ups_drop(u->buffers[i].store);
			memset(&u->buffers[i], 0, sizeof(u->buffers[i]));
		}
	for (i = 0; i < count; i++)
	{
		pgs_ups_buffer *b = pgs_ups_follow(u, maps[i].fbp);
		if (!b->store || shown)
			continue;
		b->done = 1;
		if (!b->store->count && !b->store->parent)
			continue;
		pgs_ups_build(u, b->store, &maps[i], out, frame);
		shown = 1;
	}
	u->decided = 0;
	if (!shown)
	{
		/* what comes next is not the frame after the last one shown */
		u->num_prev = 0;
		u->shown_serial = 0;
		u->reset_pending = 1;
		return 0;
	}
	frame->reset = u->reset_pending;
	u->reset_pending = 0;
	return 1;
}

int pgs_upscaler_lod_bias(float mip_bias, uint32_t render_width, uint32_t native_width)
{
	double bias = mip_bias;
	if (render_width && native_width)
		bias -= log((double)render_width / (double)native_width) / log(2.0);
	bias *= 16.0;
	/* (sharper only: a LOD past the game's own is no upscaler's to ask) */
	if (!(bias < 0.0))
		return 0;
	return bias < -128.0 ? -128 : (int)(bias - 0.5);
}

uint32_t pgs_upscaler_lod(uint32_t tex, uint32_t tex2, int bias)
{
	const uint32_t mask = ((1u << TEX2_K_BITS) - 1u) << TEX2_K_OFFSET;
	const int32_t half = 1 << (TEX2_K_BITS - 1);
	int32_t k;
	if (!bias || (tex2 >> TEX2_FIXED_LOD_OFFSET & 1u) || !(tex & TEX_SAMPLER_MAG_LINEAR_BIT) ||
	    !(tex >> TEX_MAX_MIP_LEVEL_OFFSET & ((1u << TEX_MAX_MIP_LEVEL_BITS) - 1u)))
		return tex2;
	/* K, signed */
	k = (int32_t)((tex2 & mask) >> TEX2_K_OFFSET);
	k = (k ^ half) - half + bias;
	if (k < -half)
		k = -half;
	return (tex2 & ~mask) | ((uint32_t)k << TEX2_K_OFFSET & mask);
}

static int pgs_ups_fits(const pgs_upscaler_range *range, uint32_t width, uint32_t height, int factor)
{
	const uint32_t w = width << factor, h = height << factor;
	return w >= range->min_width && w <= range->max_width && h >= range->min_height && h <= range->max_height;
}

int pgs_upscaler_factor(const pgs_upscaler_range *range, uint32_t width, uint32_t height, int max_log2, int current)
{
	int best = -1, f;
	const uint64_t wanted = (uint64_t)range->want_width * range->want_height;

	if (current >= 0 && current <= max_log2 && pgs_ups_fits(range, width, height, current))
		return current;
	for (f = 0; f <= max_log2; f++)
	{
		const uint64_t pixels = (uint64_t)(width << f) * (height << f);
		/* Each grid costs four times as many samples as the last.
		 * Compare pixel ratios at the geometric midpoint and keep
		 * the cheaper grid on a tie. Both dimensions must fit. */
		if (!pgs_ups_fits(range, width, height, f))
			continue;
		if (best >= 0 && wanted <= pixels / 2)
			break;
		best = f;
	}
	return best;
}
