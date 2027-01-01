/* SPDX-License-Identifier: LGPL-3.0+ */

/* SPIR-V of one function in SSA form to AIR (pgs_spv_air.h). MSVC C89.
 * After parallel-n64's spvg_air.c.
 *
 * A SPIR-V value is its scalars, flattened in order, in one pool: a
 * constant's are its bits, anything else's the AIR values made for it.
 * Apple's compilers take scalars as well as vectors, and their GPUs have
 * only the former. An integer of fewer than 32 bits is 32 of them, as its
 * type extends it.
 *
 * A pointer is a variable, a place in it and the type there. The place is
 * in units of the smallest scalar a buffer has (the offsets and strides the
 * module declares), and in scalars for a local variable and for what a
 * threadgroup shares, which are arrays of i32 whatever their type: a float
 * or a bool is converted as it is loaded and stored. An index that is no
 * constant adds to the place at run time.
 *
 * An integer shifted by more than it has bits is undefined in LLVM as in
 * SPIR-V, but Metal's own language takes the low five bits, as every GPU
 * and D3D do, so this says so. */

#include <stdlib.h>
#include <string.h>

#include "pgs_spv_air.h"
#include "pgs_spv_module.h"

/* an image that is one of an array's, chosen as the shader runs: what its
 * number is then (spvg_id's .b) */
#define SPVG_ANY_TEXTURE 0xffffffffu

#define SPVG_MODULE(c) ((air_module*)(void*)((uint8_t*)(c) + sizeof(spvg_ctx)))

size_t spvg_air_scratch_size(void) { return sizeof(spvg_ctx) + air_module_size(); }

int spvg_air_refused_at(const void *scratch, unsigned *opcode)
{
	const spvg_ctx *c = (const spvg_ctx*)scratch;
	if (opcode)
		*opcode = c->refused_op;
	return c->refused_at;
}

static unsigned air_type_of(unsigned cls)
{
	return cls == SPVG_C_BOOL ? AIR_T_I1 : cls == SPVG_C_FLOAT ? AIR_T_F1 : AIR_T_I32;
}

/* scalar @k of a value or a constant */
static air_ref val(spvg_ctx *c, uint32_t id, unsigned k)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_id *e = id_of(c, id);
	if (e->kind == SPVG_K_CONST)
	{
		const unsigned cls = scalar_at(c, e->type, k, NULL);
		const uint32_t bits = c->pool[e->a + k];
		if (cls == SPVG_C_BOOL)
			return air_i1(m, bits != 0);
		if (cls == SPVG_C_FLOAT)
			return air_f32(m, bits);
		return air_i32(m, (int32_t)bits);
	}
	if (e->kind != SPVG_K_VALUE || k >= type_of(c, e->type)->scalars)
	{
		SPVG_REFUSE(c);
		return air_i32(m, 0);
	}
	return c->pool[e->a + k];
}

/* an operand's scalar for a result's @k: its own, or the one that every
 * component takes */
static air_ref operand(spvg_ctx *c, uint32_t id, unsigned k)
{
	const spvg_id *e = id_of(c, id);
	return val(c, id, type_of(c, e->type)->scalars > 1 ? k : 0);
}

/* and whether that is a constant, and which */
static int constant_operand(spvg_ctx *c, uint32_t id, unsigned k, uint32_t *bits)
{
	const spvg_id *e = id_of(c, id);
	if (e->kind != SPVG_K_CONST)
		return 0;
	*bits = c->pool[e->a + (type_of(c, e->type)->scalars > 1 ? k : 0)];
	return 1;
}

static air_ref vector_of(spvg_ctx *c, unsigned type, unsigned n, const air_ref *scalars)
{
	air_module *m = SPVG_MODULE(c);
	air_ref v;
	unsigned i;
	if (n == 1)
		return scalars[0];
	v = air_undef(m, type);
	for (i = 0; i < n; i++)
		v = air_insert(m, v, scalars[i], i);
	return v;
}

/* ---- what the function takes and gives ---- */

static int is_buffer(spvg_ctx *c, unsigned var)
{
	const unsigned sc = id_of(c, c->vars[var].id)->sc;
	return sc == SPVG_SC_STORAGE_BUFFER || sc == SPVG_SC_UNIFORM;
}

/* the variable @id is into, plus one: an access chain's .n before there is
 * a pointer for it */
static uint32_t variable_of(spvg_ctx *c, uint32_t id)
{
	const spvg_id *e = id_of(c, id);
	return e->kind == SPVG_K_VAR ? e->a + 1 : e->kind == SPVG_K_NONE ? e->n : 0;
}

/* What the code there is a way to names: the variables it uses, which
 * textures of an array of them, and the buffers it writes to (through a
 * pointer into one of its variables, or an atomic's). */
static void find_used(spvg_ctx *c, uint8_t *written, uint32_t *textures)
{
	unsigned at, b, i, j;
	for (b = 0; b < c->n_blocks; b++)
		for (at = c->blocks[b].first; c->blocks[b].there && at <= c->blocks[b].last && SPVG_OK(c); at += c->w[at] >> 16)
		{
			const uint32_t *w = &c->w[at];
			const unsigned op = w[0] & 0xffffu;
			uint32_t through = 0, var = 0;
			if (op == 65 || op == 66)
			{
				var = variable_of(c, w[3]);
				id_of(c, w[2])->n = var;
				if (var && type_of(c, c->vars[var - 1].type)->tkind == SPVG_T_ARRAY
						&& id_of(c, c->vars[var - 1].id)->sc == SPVG_SC_UNIFORM_CONSTANT)
				{
					const spvg_id *which = id_of(c, w[4]);
					const unsigned many = type_of(c, c->vars[var - 1].type)->n;
					if (many > 32 || (which->kind == SPVG_K_CONST && c->pool[which->a] >= many))
						SPVG_REFUSE(c);
					else if (which->kind == SPVG_K_CONST)
						textures[var - 1] |= 1u << c->pool[which->a];
					else /* any of them: what is loaded through it says so */
					{
						textures[var - 1] = many == 32 ? 0xffffffffu : (1u << many) - 1;
						id_of(c, w[2])->scalars = many;
					}
				}
			}
			else if (op == 61)
			{
				var = variable_of(c, w[3]);
				if (id_of(c, w[3])->kind == SPVG_K_NONE)
					id_of(c, w[2])->scalars = id_of(c, w[3])->scalars;
			}
			else if (op == 86 || op == 100)
				id_of(c, w[2])->scalars = id_of(c, w[3])->scalars;
			else if (op == 88 && id_of(c, w[3])->scalars) /* (image_sample) */
				c->blocks[b].added += id_of(c, w[3])->scalars + 1;
			else if (op == 62)
				var = through = w[1];
			else if (op == 229 || (op >= 234 && op <= 242))
				var = through = w[3];
			if (through)
			{
				var = variable_of(c, through);
				if (var && is_buffer(c, var - 1))
					written[var - 1] = 1;
			}
			if (var)
				c->vars[var - 1].used = 1;
		}
	/* (a binding's two variables, of two types, are one buffer) */
	for (i = 0; i < c->n_vars; i++)
		for (j = 0; j < c->n_vars; j++)
			if (written[j] && is_buffer(c, i) && c->deco[c->vars[i].id].set == c->deco[c->vars[j].id].set
					&& c->deco[c->vars[i].id].binding == c->deco[c->vars[j].id].binding)
				written[i] = 1;
}

/* the logarithm of a type's smallest scalar's bytes */
static unsigned smallest(spvg_ctx *c, uint32_t type)
{
	const spvg_id *t = type_of(c, type);
	unsigned i, least = 2;
	switch (t->tkind)
	{
		case SPVG_T_INT:
			return t->scalar >= SPVG_C_S8 ? 0 : t->scalar >= SPVG_C_S16 ? 1 : 2;
		case SPVG_T_VECTOR: case SPVG_T_ARRAY: case SPVG_T_RUNTIME_ARRAY:
			return smallest(c, t->a);
		case SPVG_T_STRUCT:
			for (i = 0; i < t->n && SPVG_OK(c); i++)
			{
				const unsigned n = smallest(c, c->members[t->b + i].type);
				least = n < least ? n : least;
			}
			break;
		default:
			break;
	}
	return least;
}

static spvg_air_place *give_place(spvg_ctx *c, spvg_air_info *info, unsigned set, unsigned binding, unsigned kind,
	unsigned index, int is_written)
{
	spvg_air_place *p;
	if (info->n_places >= SPVG_AIR_MAX_PLACES)
	{
		SPVG_REFUSE(c);
		return &info->places[0];
	}
	p = &info->places[info->n_places++];
	p->set = (uint16_t)set;
	p->binding = (uint16_t)binding;
	p->kind = (uint8_t)kind;
	p->index = (uint8_t)index;
	p->is_written = (uint8_t)is_written;
	p->is_array = 0;
	return p;
}

/* whether variable @a comes before @b in Metal's rows */
static int comes_before(const spvg_ctx *c, unsigned a, unsigned b)
{
	const spvg_deco *x = &c->deco[c->vars[a].id], *y = &c->deco[c->vars[b].id];
	if (x->set != y->set)
		return x->set < y->set;
	if (x->binding != y->binding)
		return x->binding < y->binding;
	return a < b;
}

static void declare_input(spvg_ctx *c, spvg_var *v, const spvg_deco *d)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_id *t = type_of(c, v->type);
	const unsigned n = t->scalars;
	air_ref all;
	unsigned k;
	v->what = SPVG_V_INPUT;
	if (!v->used)
		return;
	if (d->flags & 4)
	{
		if (c->stage == 5 && (d->builtin == 28 || d->builtin == 26 || d->builtin == 27) && n == 3)
			all = air_thread(m, d->builtin == 28 ? AIR_THREAD_IN_GRID : d->builtin == 26 ? AIR_THREADGROUP_IN_GRID
					: AIR_THREAD_IN_THREADGROUP);
		else if (c->stage == 5 && d->builtin == 29 && n == 1)
			all = air_thread(m, AIR_THREAD_INDEX_IN_THREADGROUP);
		else if (c->stage == 5 && n == 1 && (d->builtin == 40 || d->builtin == 41 || d->builtin == 36))
		{
			all = air_thread(m, d->builtin == 40 ? AIR_SIMD_GROUP_INDEX : d->builtin == 41 ? AIR_SIMD_LANE : AIR_SIMD_WIDTH);
			c->flags |= SPVG_USES_SIMD;
		}
		else if (c->stage == 0 && d->builtin == 42 && n == 1)
			all = air_vertex_id(m);
		else if (c->stage == 0 && d->builtin == 43 && n == 1)
			all = air_instance_id(m);
		else if (c->stage == 4 && d->builtin == 15 && n == 4)
			all = air_frag_coord(m);
		else
		{
			SPVG_REFUSE(c);
			return;
		}
	}
	else if ((d->flags & 64) && t->scalar == SPVG_C_FLOAT && n >= 1 && n <= 4 && c->stage != 5
			&& (t->tkind == SPVG_T_FLOAT || t->tkind == SPVG_T_VECTOR))
		all = c->stage == 0 ? air_attribute(m, AIR_T_F1 + n - 1, d->location)
			: air_varying(m, AIR_T_F1 + n - 1, d->location, (d->flags & 128) ? AIR_FLAT : AIR_SMOOTH);
	else if (c->stage == 4 && (d->flags & 64) && (d->flags & 128) && n == 1 && t->scalar == SPVG_C_UINT)
		all = air_varying(m, AIR_T_I32, d->location, AIR_FLAT);
	else
	{
		SPVG_REFUSE(c);
		return;
	}
	v->handle = all;
	v->array_type = pool_take(c, n); /* its scalars, once there are instructions */
	for (k = 0; k < n && SPVG_OK(c); k++)
		c->pool[v->array_type + k] = AIR_NONE;
}

static void declare_output(spvg_ctx *c, spvg_var *v, const spvg_deco *d)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_id *t = type_of(c, v->type);
	const unsigned n = t->scalars;
	v->what = SPVG_V_LOCAL;
	v->is_float = t->scalar == SPVG_C_FLOAT;
	if (c->stage == 0 && t->tkind == SPVG_T_STRUCT && v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 32) && n >= 4)
	{
		v->output = SPVG_OUT_POSITION;
		v->element = (uint8_t)air_out_position(m);
	}
	else if ((d->flags & 64) && n >= 1 && n <= 4 && (t->tkind == SPVG_T_VECTOR || t->tkind == SPVG_T_FLOAT || t->tkind == SPVG_T_INT)
			&& (v->is_float || (t->scalar == SPVG_C_UINT && n == (c->stage == 4 ? 4u : 1u))))
	{
		v->output = SPVG_OUT_ELEMENT;
		v->element = (uint8_t)(c->stage == 0 ? air_out_varying(m, v->is_float ? AIR_T_F1 + n - 1 : AIR_T_I32, d->location)
			: v->is_float ? air_out_color(m, AIR_T_F1 + n - 1, d->location) : air_out_color_uint(m, d->location));
	}
	else
		SPVG_REFUSE(c);
}

/* The function's arguments and results, in the order Metal's compiler has
 * them, then the first block's top. */
static void declare(spvg_ctx *c, spvg_air_info *info)
{
	air_module *m = SPVG_MODULE(c);
	uint8_t written[SPVG_MAX_VARS], order[SPVG_MAX_VARS];
	uint32_t textures[SPVG_MAX_VARS];
	unsigned n_bound = 0, n_buffers = 0, n_textures = 0, n_samplers = 0, i, k;
	int pass;

	memset(written, 0, sizeof(written));
	memset(textures, 0, sizeof(textures));
	find_used(c, written, textures);
	number_blocks(c);
	/* (the position first of a vertex function's results) */
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
		{
			spvg_var *v = &c->vars[i];
			const unsigned sc = id_of(c, v->id)->sc;
			const int is_position = v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 32);
			if (sc == SPVG_SC_OUTPUT && c->stage != 5 && is_position == !pass)
				declare_output(c, v, &c->deco[v->id]);
			else if (sc == SPVG_SC_INPUT && !pass)
				declare_input(c, v, &c->deco[v->id]);
		}
	for (i = 0; i < c->n_vars; i++)
	{
		const unsigned sc = id_of(c, c->vars[i].id)->sc;
		if (!c->vars[i].used || (sc != SPVG_SC_STORAGE_BUFFER && sc != SPVG_SC_UNIFORM && sc != SPVG_SC_UNIFORM_CONSTANT))
			continue;
		for (k = n_bound++; k > 0 && comes_before(c, i, order[k - 1]); k--)
			order[k] = order[k - 1];
		order[k] = (uint8_t)i;
	}

	/* the buffers */
	for (k = 0; k < n_bound && SPVG_OK(c); k++)
	{
		spvg_var *v = &c->vars[order[k]];
		const spvg_deco *d = &c->deco[v->id];
		const spvg_id *t = type_of(c, v->type);
		const unsigned sc = id_of(c, v->id)->sc;
		const int is_storage = sc == SPVG_SC_STORAGE_BUFFER
			|| (sc == SPVG_SC_UNIFORM && v->type < SPVG_MAX_IDS && (c->deco[v->type].flags & 16));
		if (sc == SPVG_SC_UNIFORM_CONSTANT)
		{
			if ((t->tkind == SPVG_T_IMAGE || t->tkind == SPVG_T_SAMPLED_IMAGE) && (t->b & 0xffu) == 5 && t->b >> 8 == 1)
			{
				v->what = SPVG_V_IMAGE;
				v->shape = 10;
				v->handle = air_words(m, n_buffers, AIR_WORDS_READ);
				give_place(c, info, d->set, d->binding, SPVG_AIR_TEXELS, n_buffers++, 0);
			}
			continue;
		}
		v->what = is_storage ? SPVG_V_RAW_BUFFER : SPVG_V_CBUFFER;
		v->constant = (uint8_t)!is_storage;
		v->unit = (uint8_t)smallest(c, v->type);
		if (k)
		{
			/* a buffer the module declares twice, as two types: one argument */
			const spvg_var *before = &c->vars[order[k - 1]];
			const spvg_deco *b = &c->deco[before->id];
			if (b->set == d->set && b->binding == d->binding)
			{
				if (before->what != v->what)
					SPVG_REFUSE(c);
				v->handle = before->handle;
				continue;
			}
		}
		v->handle = air_words(m, n_buffers, !is_storage ? AIR_WORDS_CONSTANT : written[order[k]] ? AIR_WORDS_READ_WRITE
				: AIR_WORDS_READ);
		give_place(c, info, d->set, d->binding, is_storage ? SPVG_AIR_BUFFER : SPVG_AIR_CONSTANTS, n_buffers++,
				written[order[k]]);
		/* Metal 1.1's fragment functions only read */
		if (written[order[k]] && c->stage != 5)
			SPVG_REFUSE(c);
	}
	for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
		if (id_of(c, c->vars[i].id)->sc == SPVG_SC_PUSH_CONSTANT && c->vars[i].used)
		{
			c->vars[i].what = SPVG_V_CBUFFER;
			c->vars[i].constant = 1;
			c->vars[i].unit = (uint8_t)smallest(c, c->vars[i].type);
			c->vars[i].handle = air_words(m, n_buffers, AIR_WORDS_CONSTANT);
			give_place(c, info, 0, 0, SPVG_AIR_PUSH, n_buffers++, 0);
		}

	/* the textures, then the samplers: those that are one with a texture,
	 * and the others */
	for (pass = 0; pass < 2; pass++)
		for (k = 0; k < n_bound && SPVG_OK(c); k++)
		{
			spvg_var *v = &c->vars[order[k]];
			const spvg_deco *d = &c->deco[v->id];
			const spvg_id *t = type_of(c, v->type);
			const int many = t->tkind == SPVG_T_ARRAY;
			unsigned dim, sampled, arrayed, each, n = many ? t->n : 1;
			if (id_of(c, v->id)->sc != SPVG_SC_UNIFORM_CONSTANT || v->shape == 10)
				continue;
			if (many)
				t = type_of(c, t->a);
			if (pass)
			{
				if (t->tkind == SPVG_T_SAMPLED_IMAGE || t->tkind == SPVG_T_SAMPLER)
				{
					v->sampler = air_sampler(m, n_samplers);
					give_place(c, info, d->set, d->binding, SPVG_AIR_SAMPLER, n_samplers++, 0);
				}
				if (t->tkind == SPVG_T_SAMPLER)
					v->what = SPVG_V_SAMPLER;
				continue;
			}
			if (t->tkind == SPVG_T_SAMPLER && !many)
				continue;
			dim = t->b & 0xffu;
			sampled = (t->b >> 8) & 0xffu;
			arrayed = t->b >> 16;
			if ((t->tkind != SPVG_T_IMAGE && t->tkind != SPVG_T_SAMPLED_IMAGE) || dim != 1 || (sampled != 1 && sampled != 2)
					|| (t->scalar != SPVG_C_FLOAT && t->scalar != SPVG_C_UINT) || (many && t->tkind == SPVG_T_SAMPLED_IMAGE)
					|| (sampled == 2 && (c->stage != 5 || many)) || n > 32)
			{
				SPVG_REFUSE(c);
				break;
			}
			v->what = many ? SPVG_V_IMAGES : SPVG_V_IMAGE;
			v->shape = (uint8_t)(arrayed ? 7 : 2);
			v->is_float = t->scalar == SPVG_C_FLOAT;
			v->array_type = pool_take(c, n);
			for (each = 0; each < n && SPVG_OK(c); each++)
			{
				air_ref handle = AIR_NONE;
				if (!many || (textures[order[k]] >> each & 1u))
				{
					handle = sampled == 2 ? air_texture_written(m, n_textures, !v->is_float, (int)arrayed)
						: arrayed ? air_texture_array(m, n_textures, !v->is_float)
						: air_texture(m, n_textures, 0, !v->is_float);
					give_place(c, info, d->set, d->binding + each, SPVG_AIR_TEXTURE, n_textures++, sampled == 2)->is_array
						= (uint8_t)arrayed;
				}
				c->pool[v->array_type + each] = handle;
			}
			v->handle = c->pool[v->array_type];
		}

	/* the first block: the inputs' scalars, the results' places, and a
	 * buffer's words as the smaller scalars they are */
	for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
	{
		spvg_var *v = &c->vars[i];
		const spvg_id *t = type_of(c, v->type);
		if (!v->used && v->what != SPVG_V_LOCAL)
			continue;
		if (v->what == SPVG_V_INPUT)
			for (k = 0; k < t->scalars; k++)
				c->pool[v->array_type + k] = t->scalars == 1 ? v->handle : air_extract(m, v->handle, k);
		else if (v->what == SPVG_V_LOCAL)
		{
			v->array_type = air_array_type(m, AIR_T_I32, t->scalars);
			v->handle = air_alloca(m, v->array_type);
		}
		else if (id_of(c, v->id)->sc == SPVG_SC_WORKGROUP)
		{
			if (!t->scalars || t->scalars > 8192)
				SPVG_REFUSE(c);
			v->what = SPVG_V_SHARED;
			v->handle = air_shared_words(m, t->scalars);
		}
		else if ((v->what == SPVG_V_RAW_BUFFER || v->what == SPVG_V_CBUFFER) && v->unit < 2)
		{
			v->small_handle[1] = air_cast(m, AIR_BITCAST, v->handle, v->constant ? AIR_T_HALVES_CONSTANT : AIR_T_HALVES_DEVICE);
			if (!v->unit)
				v->small_handle[0] = air_cast(m, AIR_BITCAST, v->handle, v->constant ? AIR_T_BYTES_CONSTANT : AIR_T_BYTES_DEVICE);
		}
		else if (v->what == SPVG_V_NONE)
			SPVG_REFUSE(c);
	}
	if (n_buffers > 31 || n_textures > 31 || n_samplers > 16)
		SPVG_REFUSE(c);
}

/* ---- memory ---- */

/* a pointer's place, @more words or scalars on */
static air_ref place(spvg_ctx *c, const spvg_ptr *p, uint32_t more)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref fixed = air_i32(m, (int32_t)(p->offset + more));
	if (!p->has_dynamic)
		return fixed;
	if (p->offset + more == 0)
		return p->dynamic;
	return air_binop(m, AIR_ADD, p->dynamic, fixed);
}

/* @v, 32 bits, as the low ones of a scalar of class @cls extend */
static air_ref extended(spvg_ctx *c, air_ref v, unsigned cls)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned bits = SPVG_C_BITS(cls);
	if (bits == 32)
		return v;
	if (SPVG_C_IS_SIGNED(cls))
		return air_binop(m, AIR_ASHR, air_binop(m, AIR_SHL, v, air_i32(m, (int32_t)(32 - bits))),
			air_i32(m, (int32_t)(32 - bits)));
	return air_binop(m, AIR_AND, v, air_i32(m, (int32_t)((1u << bits) - 1)));
}

/* an i32 of memory as a scalar of class @cls, and back */
static air_ref from_bits(spvg_ctx *c, air_ref bits, unsigned cls)
{
	air_module *m = SPVG_MODULE(c);
	if (cls == SPVG_C_FLOAT)
		return air_cast(m, AIR_BITCAST, bits, AIR_T_F1);
	if (cls == SPVG_C_BOOL)
		return air_cmp(m, AIR_ICMP_NE, bits, air_i32(m, 0));
	return bits;
}

static air_ref to_bits(spvg_ctx *c, air_ref v, unsigned cls)
{
	air_module *m = SPVG_MODULE(c);
	if (cls == SPVG_C_FLOAT)
		return air_cast(m, AIR_BITCAST, v, AIR_T_I32);
	if (cls == SPVG_C_BOOL)
		return air_cast(m, AIR_ZEXT, v, AIR_T_I32);
	return v;
}

/* where scalar @k of what @p points to is in memory; its class in @cls */
static air_ref word_at(spvg_ctx *c, const spvg_ptr *p, unsigned k, unsigned *cls)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_var *v = &c->vars[p->var];
	uint32_t bytes = 0;
	*cls = scalar_at(c, p->type, k, &bytes);
	switch (v->what)
	{
		case SPVG_V_RAW_BUFFER: case SPVG_V_CBUFFER:
		{
			const unsigned size = SPVG_C_BITS(*cls) == 8 ? 0 : SPVG_C_BITS(*cls) == 16 ? 1 : 2;
			const uint32_t at = p->offset + (bytes >> v->unit);
			if (size < v->unit || (bytes & ((1u << v->unit) - 1)) || (at & ((1u << (size - v->unit)) - 1)))
				SPVG_REFUSE(c);
			else
			{
				const unsigned down = size - v->unit;
				air_ref where = air_i32(m, (int32_t)(at >> down));
				if (p->has_dynamic)
				{
					const air_ref dynamic = down ? air_binop(m, AIR_LSHR, p->dynamic, air_i32(m, (int32_t)down)) : p->dynamic;
					where = at ? air_binop(m, AIR_ADD, dynamic, where) : dynamic;
				}
				return air_word(m, size == 2 ? v->handle : v->small_handle[size], where);
			}
			return v->handle;
		}
		case SPVG_V_LOCAL: case SPVG_V_SHARED:
			return air_element(m, v->handle, place(c, p, k));
		default: break;
	}
	SPVG_REFUSE(c);
	return v->handle;
}

static int in_a_buffer(const spvg_var *v) { return v->what == SPVG_V_RAW_BUFFER || v->what == SPVG_V_CBUFFER; }

static void load(spvg_ctx *c, const spvg_ptr *p, unsigned count, uint32_t out)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_var *v = &c->vars[p->var];
	unsigned k;
	for (k = 0; k < count && SPVG_OK(c); k++)
	{
		unsigned cls;
		air_ref at;
		if (v->what == SPVG_V_INPUT)
		{
			if (p->has_dynamic)
				SPVG_REFUSE(c);
			else
				c->pool[out + k] = c->pool[v->array_type + p->offset + k];
			continue;
		}
		at = word_at(c, p, k, &cls);
		if (!SPVG_OK(c))
			return;
		if (in_a_buffer(v) && SPVG_C_BITS(cls) < 32)
			c->pool[out + k] = air_cast(m, SPVG_C_IS_SIGNED(cls) ? AIR_SEXT : AIR_ZEXT,
				air_load(m, at, SPVG_C_BITS(cls) / 8), AIR_T_I32);
		else
			c->pool[out + k] = from_bits(c, air_load(m, at, 4), cls);
	}
}

static void store(spvg_ctx *c, const spvg_ptr *p, uint32_t value_id)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_var *v = &c->vars[p->var];
	const unsigned count = type_of(c, p->type)->scalars;
	unsigned k;
	if (v->what == SPVG_V_CBUFFER)
		SPVG_REFUSE(c);
	for (k = 0; k < count && SPVG_OK(c); k++)
	{
		unsigned cls;
		const air_ref at = word_at(c, p, k, &cls);
		if (!SPVG_OK(c))
			return;
		if (in_a_buffer(v) && SPVG_C_BITS(cls) < 32)
			air_store(m, at, air_cast(m, AIR_TRUNC, val(c, value_id, k), SPVG_C_BITS(cls) == 8 ? AIR_T_I8 : AIR_T_I16),
				SPVG_C_BITS(cls) / 8);
		else
			air_store(m, at, to_bits(c, val(c, value_id, k), cls), 4);
	}
}

/* Where the function returns: what the output variables hold. A fragment
 * that was discarded (@gone) has nothing to give. */
static void give_results(spvg_ctx *c, int gone)
{
	air_module *m = SPVG_MODULE(c);
	air_ref results[SPVG_MAX_VARS];
	unsigned i, k;
	for (i = 0; i < c->n_vars && SPVG_OK(c); i++)
	{
		const spvg_var *v = &c->vars[i];
		const unsigned n = v->output == SPVG_OUT_POSITION ? 4 : v->output ? type_of(c, v->type)->scalars : 0;
		const int is_float = v->is_float || v->output == SPVG_OUT_POSITION;
		const unsigned type = is_float ? AIR_T_F1 + n - 1 : AIR_T_I32 + n - 1;
		air_ref x[4];
		if (!n || v->element >= SPVG_MAX_VARS)
			continue;
		if (gone)
		{
			results[v->element] = air_zero(m, type);
			continue;
		}
		for (k = 0; k < n; k++)
		{
			x[k] = air_load(m, air_element(m, v->handle, air_i32(m, (int32_t)k)), 4);
			if (is_float)
				x[k] = air_cast(m, AIR_BITCAST, x[k], AIR_T_F1);
		}
		if (v->output == SPVG_OUT_POSITION)
			x[1] = air_binop(m, AIR_SUB, air_f32(m, 0x80000000u), x[1]);
		results[v->element] = vector_of(c, type, n, x);
	}
	air_ret(m, results);
}

/* OpAccessChain: each index a step into the type, and into the place */
static void access_chain(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	spvg_ptr whole, p;
	spvg_id *e = id_of(c, w[2]);
	unsigned i, in_buffer, small;
	p = *ptr_of(c, w[3], &whole);
	in_buffer = in_a_buffer(&c->vars[p.var]);
	small = c->vars[p.var].unit;
	if (c->vars[p.var].what == SPVG_V_IMAGES) /* one of them: a pointer with its number */
	{
		if (count != 5 || e->kind != SPVG_K_NONE)
		{
			SPVG_REFUSE(c);
			return;
		}
		e->kind = SPVG_K_IMAGE;
		e->type = w[1];
		e->a = p.var;
		/* (as find_used counted its blocks, whatever the number has turned
		 * out to be since) */
		e->b = id_of(c, w[2])->scalars ? SPVG_ANY_TEXTURE : const_of(c, w[4]);
		e->scalars = e->b == SPVG_ANY_TEXTURE ? val(c, w[4], 0) : 0; /* (the AIR value that says which) */
		e->n = 0;
		return;
	}
	for (i = 4; i < count && SPVG_OK(c); i++)
	{
		const spvg_id *t = type_of(c, p.type);
		const spvg_id *index = id_of(c, w[i]);
		uint32_t unit;
		if (t->tkind == SPVG_T_STRUCT)
		{
			const uint32_t member = const_of(c, w[i]);
			unsigned k;
			if (member >= t->n || (in_buffer && (c->members[t->b + member].offset & ((1u << small) - 1))))
			{
				SPVG_REFUSE(c);
				return;
			}
			if (in_buffer)
				p.offset += c->members[t->b + member].offset >> small;
			else
				for (k = 0; k < member; k++)
					p.offset += type_of(c, c->members[t->b + k].type)->scalars;
			p.type = c->members[t->b + member].type;
			continue;
		}
		if (t->tkind == SPVG_T_VECTOR)
			unit = in_buffer ? (SPVG_C_BITS(t->scalar) / 8) >> small : 1;
		else if (t->tkind == SPVG_T_ARRAY || t->tkind == SPVG_T_RUNTIME_ARRAY)
			unit = !in_buffer ? type_of(c, t->a)->scalars : (t->b & ((1u << small) - 1)) ? 0 : t->b >> small;
		else
			unit = 0;
		if (!unit)
		{
			SPVG_REFUSE(c);
			return;
		}
		if (index->kind == SPVG_K_CONST)
			p.offset += c->pool[index->a] * unit;
		else
		{
			air_ref by = val(c, w[i], 0);
			if (unit != 1)
				by = air_binop(m, AIR_MUL, by, air_i32(m, (int32_t)unit));
			p.dynamic = p.has_dynamic ? air_binop(m, AIR_ADD, p.dynamic, by) : by;
			p.has_dynamic = 1;
		}
		p.type = t->a;
	}
	if (c->n_ptrs >= SPVG_MAX_PTRS || e->kind != SPVG_K_NONE)
	{
		SPVG_REFUSE(c);
		return;
	}
	e->kind = SPVG_K_PTR;
	e->type = w[1];
	e->a = c->n_ptrs;
	c->ptrs[c->n_ptrs++] = p;
}

/* ---- arithmetic ---- */

/* the high word of an unsigned product, in 16-bit halves: older GPUs of
 * Metal's have no 64-bit integers */
static air_ref mul_high_unsigned(spvg_ctx *c, air_ref a, air_ref b)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref mask = air_i32(m, 0xffff), sixteen = air_i32(m, 16);
	const air_ref al = air_binop(m, AIR_AND, a, mask), ah = air_binop(m, AIR_LSHR, a, sixteen);
	const air_ref bl = air_binop(m, AIR_AND, b, mask), bh = air_binop(m, AIR_LSHR, b, sixteen);
	const air_ref t = air_binop(m, AIR_MUL, al, bl);
	const air_ref w1 = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, ah, bl), air_binop(m, AIR_LSHR, t, sixteen));
	const air_ref w2 = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, al, bh), air_binop(m, AIR_AND, w1, mask));
	return air_binop(m, AIR_ADD, air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, ah, bh), air_binop(m, AIR_LSHR, w1, sixteen)),
			air_binop(m, AIR_LSHR, w2, sixteen));
}

/* the one of @a and @b that @predicate holds for against the other */
static air_ref pick(spvg_ctx *c, unsigned predicate, air_ref a, air_ref b)
{
	air_module *m = SPVG_MODULE(c);
	return air_select(m, air_cmp(m, predicate, a, b), a, b);
}

static air_ref call2(spvg_ctx *c, unsigned fn, air_ref a, air_ref b)
{
	air_ref args[2];
	args[0] = a;
	args[1] = b;
	return air_call(SPVG_MODULE(c), fn, args, 2);
}

static air_ref shift(spvg_ctx *c, unsigned op, air_ref a, uint32_t by, unsigned k)
{
	air_module *m = SPVG_MODULE(c);
	uint32_t bits;
	if (constant_operand(c, by, k, &bits))
		return (bits & 31u) ? air_binop(m, op, a, air_i32(m, (int32_t)(bits & 31u))) : a;
	return air_binop(m, op, a, air_binop(m, AIR_AND, operand(c, by, k), air_i32(m, 31)));
}

/* BitFieldSExtract, BitFieldUExtract: @width bits of @a from @offset on */
static air_ref bit_field(spvg_ctx *c, int is_signed, air_ref a, uint32_t offset, uint32_t width, unsigned k)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned down = is_signed ? AIR_ASHR : AIR_LSHR;
	const air_ref low = air_i32(m, 31);
	uint32_t o = 0, n = 0;
	air_ref over, up, r;
	if (constant_operand(c, offset, k, &o) & constant_operand(c, width, k, &n))
	{
		/* (past the value's end it is undefined, as where the constants leave
		 * the branch it is in out) */
		if (!n || n > 32 || o > 32 - n)
			return air_i32(m, 0);
		r = o + n < 32 ? air_binop(m, AIR_SHL, a, air_i32(m, (int32_t)(32 - n - o))) : a;
		return n < 32 ? air_binop(m, down, r, air_i32(m, (int32_t)(32 - n))) : r;
	}
	over = air_binop(m, AIR_SUB, air_i32(m, 32), operand(c, width, k));
	up = air_binop(m, AIR_SUB, over, operand(c, offset, k));
	r = air_binop(m, AIR_SHL, a, air_binop(m, AIR_AND, up, low));
	r = air_binop(m, down, r, air_binop(m, AIR_AND, over, low));
	return air_select(m, air_cmp(m, AIR_ICMP_EQ, operand(c, width, k), air_i32(m, 0)), air_i32(m, 0), r);
}

/* BitFieldInsert: @a with the low @width bits of @b from @offset on */
static air_ref insert_bits(spvg_ctx *c, air_ref a, air_ref b, uint32_t offset, uint32_t width, unsigned k)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref all = air_i32(m, -1), low = air_i32(m, 31);
	uint32_t o = 0, n = 0;
	air_ref mask, by;
	if (constant_operand(c, offset, k, &o) & constant_operand(c, width, k, &n))
	{
		if (!n || n > 32 || o > 32 - n)
			return a;
		mask = air_i32(m, (int32_t)((n < 32 ? (1u << n) - 1 : 0xffffffffu) << o));
		b = o ? air_binop(m, AIR_SHL, b, air_i32(m, (int32_t)o)) : b;
	}
	else
	{
		/* (no bits: none, and not all 32) */
		by = operand(c, width, k);
		mask = air_binop(m, AIR_LSHR, all, air_binop(m, AIR_AND, air_binop(m, AIR_SUB, air_i32(m, 32), by), low));
		mask = air_select(m, air_cmp(m, AIR_ICMP_EQ, by, air_i32(m, 0)), by, mask);
		by = air_binop(m, AIR_AND, operand(c, offset, k), low);
		mask = air_binop(m, AIR_SHL, mask, by);
		b = air_binop(m, AIR_SHL, b, by);
	}
	return air_binop(m, AIR_XOR, a, air_binop(m, AIR_AND, air_binop(m, AIR_XOR, a, b), mask));
}

#define SPVG_ONE 0x3f800000u

/* @a times two to the @n-th, in two steps of half the exponent each, so that
 * neither is out of range where the result is not */
static air_ref times_two_to(spvg_ctx *c, air_ref a, air_ref n)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref bias = air_i32(m, 127), up = air_i32(m, 23);
	air_ref half, rest;
	n = pick(c, AIR_ICMP_SLT, pick(c, AIR_ICMP_SGT, n, air_i32(m, -252)), air_i32(m, 254));
	half = air_binop(m, AIR_ASHR, n, air_i32(m, 1));
	rest = air_binop(m, AIR_SUB, n, half);
	half = air_cast(m, AIR_BITCAST, air_binop(m, AIR_SHL, air_binop(m, AIR_ADD, half, bias), up), AIR_T_F1);
	rest = air_cast(m, AIR_BITCAST, air_binop(m, AIR_SHL, air_binop(m, AIR_ADD, rest, bias), up), AIR_T_F1);
	return air_binop(m, AIR_MUL, air_binop(m, AIR_MUL, a, half), rest);
}

/* PackUnorm4x8 and back */
static void pack(spvg_ctx *c, const uint32_t *w)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref most = air_f32(m, 0x437f0000u); /* 255 */
	const uint32_t out = result(c, w[1], w[2]);
	air_ref r = 0;
	unsigned k;
	for (k = 0; k < 4 && SPVG_OK(c); k++)
	{
		air_ref x;
		if (w[4] == 64)
		{
			x = air_binop(m, AIR_AND, k ? air_binop(m, AIR_LSHR, val(c, w[5], 0), air_i32(m, (int32_t)(8 * k))) : val(c, w[5], 0),
				air_i32(m, 255));
			c->pool[out + k] = air_binop(m, AIR_SDIV, air_convert(m, AIR_FN_F32_OF_U32, x), most);
			continue;
		}
		x = call2(c, AIR_FN_FMIN, call2(c, AIR_FN_FMAX, val(c, w[5], k), air_f32(m, 0)), air_f32(m, SPVG_ONE));
		x = air_binop(m, AIR_MUL, x, most);
		x = air_convert(m, AIR_FN_U32_OF_F32, air_call(m, AIR_FN_RINT, &x, 1));
		r = k ? air_binop(m, AIR_OR, r, air_binop(m, AIR_SHL, x, air_i32(m, (int32_t)(8 * k)))) : x;
	}
	if (w[4] == 55 && SPVG_OK(c))
		c->pool[out] = r;
}

static void ext_inst(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned n = type_of(c, w[1])->scalars;
	uint32_t out;
	unsigned k;
	if (w[3] != c->glsl || count < 6 || type_of(c, w[1])->scalar > SPVG_C_BOOL)
	{
		SPVG_REFUSE(c);
		return;
	}
	if (w[4] == 55 || w[4] == 64)
	{
		pack(c, w);
		return;
	}
	out = result(c, w[1], w[2]);
	for (k = 0; k < n && SPVG_OK(c); k++)
	{
		const air_ref a = operand(c, w[5], k);
		air_ref r;
		switch (w[4])
		{
			case 4: r = air_call(m, AIR_FN_FABS, &a, 1); break;
			case 50: /* Fma */
			{
				air_ref args[3];
				args[0] = a;
				args[1] = operand(c, w[6], k);
				args[2] = operand(c, w[7], k);
				r = air_call(m, AIR_FN_FMA, args, 3);
				break;
			}
			case 1: case 2: r = air_call(m, AIR_FN_RINT, &a, 1); break; /* Round: which way a half goes is free */
			case 8: r = air_call(m, AIR_FN_FLOOR, &a, 1); break;
			case 9: r = air_call(m, AIR_FN_CEIL, &a, 1); break;
			case 10: r = air_binop(m, AIR_SUB, a, air_call(m, AIR_FN_FLOOR, &a, 1)); break; /* Fract */
			case 30: r = air_call(m, AIR_FN_LOG2, &a, 1); break;
			case 7: /* SSign */
				r = air_select(m, air_cmp(m, AIR_ICMP_SGT, a, air_i32(m, 0)), air_i32(m, 1),
					air_binop(m, AIR_ASHR, a, air_i32(m, 31)));
				break;
			case 46: /* FMix */
			{
				const air_ref t = operand(c, w[7], k);
				r = air_binop(m, AIR_ADD, air_binop(m, AIR_MUL, a, air_binop(m, AIR_SUB, air_f32(m, SPVG_ONE), t)),
					air_binop(m, AIR_MUL, operand(c, w[6], k), t));
				break;
			}
			case 49: /* SmoothStep: of the third between the first two */
			{
				const air_ref x = air_binop(m, AIR_SDIV, air_binop(m, AIR_SUB, operand(c, w[7], k), a),
					air_binop(m, AIR_SUB, operand(c, w[6], k), a));
				const air_ref t = call2(c, AIR_FN_FMIN, call2(c, AIR_FN_FMAX, x, air_f32(m, 0)), air_f32(m, SPVG_ONE));
				r = air_binop(m, AIR_MUL, air_binop(m, AIR_MUL, t, t),
					air_binop(m, AIR_SUB, air_f32(m, 0x40400000u), air_binop(m, AIR_MUL, air_f32(m, 0x40000000u), t)));
				break;
			}
			case 53: r = times_two_to(c, a, operand(c, w[6], k)); break; /* Ldexp */
			case 5: /* SAbs */
				r = air_select(m, air_cmp(m, AIR_ICMP_SLT, a, air_i32(m, 0)), air_binop(m, AIR_SUB, air_i32(m, 0), a), a);
				break;
			case 37: r = call2(c, AIR_FN_FMIN, a, operand(c, w[6], k)); break;
			case 40: r = call2(c, AIR_FN_FMAX, a, operand(c, w[6], k)); break;
			case 43: case 81: /* FClamp, NClamp */
				r = call2(c, AIR_FN_FMIN, call2(c, AIR_FN_FMAX, a, operand(c, w[6], k)), operand(c, w[7], k));
				break;
			case 38: r = pick(c, AIR_ICMP_ULT, a, operand(c, w[6], k)); break;
			case 39: r = pick(c, AIR_ICMP_SLT, a, operand(c, w[6], k)); break;
			case 41: r = pick(c, AIR_ICMP_UGT, a, operand(c, w[6], k)); break;
			case 42: r = pick(c, AIR_ICMP_SGT, a, operand(c, w[6], k)); break;
			case 44: /* UClamp */
				r = pick(c, AIR_ICMP_ULT, pick(c, AIR_ICMP_UGT, a, operand(c, w[6], k)), operand(c, w[7], k));
				break;
			case 45: /* SClamp */
				r = pick(c, AIR_ICMP_SLT, pick(c, AIR_ICMP_SGT, a, operand(c, w[6], k)), operand(c, w[7], k));
				break;
			case 73: /* FindILsb: -1 where there is none */
				r = air_select(m, air_cmp(m, AIR_ICMP_EQ, a, air_i32(m, 0)), air_i32(m, -1),
						call2(c, AIR_FN_CTZ, a, air_i1(m, 0)));
				break;
			case 74: case 75: /* FindSMsb, FindUMsb: -1 where there is none, as of no bit set 32 are clear */
			{
				const air_ref x = w[4] == 75 ? a : air_binop(m, AIR_XOR, a, air_binop(m, AIR_ASHR, a, air_i32(m, 31)));
				r = air_binop(m, AIR_SUB, air_i32(m, 31), call2(c, AIR_FN_CLZ, x, air_i1(m, 0)));
				break;
			}
			default:
				SPVG_REFUSE(c);
				return;
		}
		c->pool[out + k] = r;
	}
}

/* ---- images ---- */

/* an image there is a name for, its handle, and the sampler it was put
 * together with, or its own */
static const spvg_var *image_of(spvg_ctx *c, uint32_t id, air_ref *handle, air_ref *sampler)
{
	const spvg_id *e = id_of(c, id);
	const spvg_var *v;
	if (e->kind != SPVG_K_IMAGE)
	{
		SPVG_REFUSE(c);
		return &c->vars[0];
	}
	v = &c->vars[e->a];
	*handle = v->shape == 10 ? v->handle : e->b == SPVG_ANY_TEXTURE ? 0 : c->pool[v->array_type + e->b];
	if (sampler)
		*sampler = e->n ? c->vars[e->n - 1].sampler : v->sampler;
	if (*handle == AIR_NONE)
		SPVG_REFUSE(c);
	return v;
}

/* @id is the image (and the sampler) that @from is */
static void same_image(spvg_ctx *c, uint32_t type, uint32_t id, uint32_t from)
{
	const spvg_id *f = id_of(c, from);
	spvg_id *e = id_of(c, id);
	if (f->kind != SPVG_K_IMAGE)
	{
		SPVG_REFUSE(c);
		return;
	}
	e->kind = SPVG_K_IMAGE;
	e->type = type;
	e->a = f->a;
	e->b = f->b;
	e->n = f->n;
	e->scalars = f->scalars;
}

/* a texel buffer's texel @at, taken out of its words */
static void texel(spvg_ctx *c, const spvg_var *v, const spvg_air_texel *texels, unsigned n_texels, air_ref at,
		unsigned n, uint32_t out)
{
	air_module *m = SPVG_MODULE(c);
	const spvg_deco *d = &c->deco[v->id];
	const spvg_air_texel *f = NULL;
	unsigned i, k, each, shift_log2;
	for (i = 0; i < n_texels; i++)
		if (texels[i].set == d->set && texels[i].binding == d->binding)
			f = &texels[i];
	if (!f || (f->bits != 8 && f->bits != 16 && f->bits != 32) || !f->components || f->components > 4)
	{
		SPVG_REFUSE(c);
		return;
	}
	each = 32u / f->bits;                 /* components in a word */
	shift_log2 = each == 4 ? 2 : each == 2 ? 1 : 0;
	for (k = 0; k < n; k++)
	{
		air_ref word, down, x;
		if (k >= f->components)
		{
			c->pool[out + k] = air_i32(m, k == 3);
			continue;
		}
		if (f->components % each == 0)
		{
			const unsigned words = f->components / each;
			word = words > 1 ? air_binop(m, AIR_MUL, at, air_i32(m, (int32_t)words)) : at;
			if (k / each)
				word = air_binop(m, AIR_ADD, word, air_i32(m, (int32_t)(k / each)));
			down = air_i32(m, (int32_t)(k % each * f->bits));
		}
		else
		{
			air_ref part = f->components > 1 ? air_binop(m, AIR_MUL, at, air_i32(m, f->components)) : at;
			if (k)
				part = air_binop(m, AIR_ADD, part, air_i32(m, (int32_t)k));
			word = air_binop(m, AIR_LSHR, part, air_i32(m, (int32_t)shift_log2));
			down = air_binop(m, AIR_SHL, air_binop(m, AIR_AND, part, air_i32(m, (int32_t)each - 1)),
					air_i32(m, f->bits == 8 ? 3 : 4));
		}
		x = air_load(m, air_word(m, v->handle, word), 4);
		if (f->bits != 32)
		{
			x = air_binop(m, AIR_LSHR, x, down);
			if (f->is_signed)
			{
				const air_ref over = air_i32(m, 32 - f->bits);
				x = air_binop(m, AIR_ASHR, air_binop(m, AIR_SHL, x, over), over);
			}
			else
				x = air_binop(m, AIR_AND, x, air_i32(m, (int32_t)((1u << f->bits) - 1)));
		}
		c->pool[out + k] = x;
	}
}

static air_ref coordinates(spvg_ctx *c, uint32_t id, unsigned type)
{
	air_ref x[2];
	x[0] = val(c, id, 0);
	x[1] = val(c, id, 1);
	return vector_of(c, type, 2, x);
}

static void image_fetch(spvg_ctx *c, const uint32_t *w, unsigned count, const spvg_air_texel *texels, unsigned n_texels)
{
	air_module *m = SPVG_MODULE(c);
	air_ref handle = 0;
	const spvg_var *v = image_of(c, w[3], &handle, NULL);
	const uint32_t out = result(c, w[1], w[2]);
	const unsigned n = type_of(c, w[1])->scalars;
	/* image operands: a level, then a constant offset */
	const unsigned mask = count >= 6 ? w[5] : 0;
	const unsigned offset_at = (mask & 2) ? 7 : 6;
	air_ref args[4], x[2], got;
	unsigned k = 0;
	if (!SPVG_OK(c))
		return;
	if (id_of(c, w[3])->b == SPVG_ANY_TEXTURE)
		SPVG_REFUSE(c);
	if (v->shape == 10)
	{
		texel(c, v, texels, n_texels, val(c, w[4], 0), n, out);
		for (k = 0; k < n && SPVG_OK(c); k++) /* (floats of 32 bits, where they are floats) */
			c->pool[out + k] = from_bits(c, c->pool[out + k], type_of(c, w[1])->scalar);
		return;
	}
	if ((mask & ~10u) || (mask && count < 6 + ((mask & 2) ? 1u : 0u) + ((mask & 8) ? 1u : 0u)))
	{
		SPVG_REFUSE(c);
		return;
	}
	x[0] = val(c, w[4], 0);
	x[1] = val(c, w[4], 1);
	if (mask & 8)
	{
		x[0] = air_binop(m, AIR_ADD, x[0], val(c, w[offset_at], 0));
		x[1] = air_binop(m, AIR_ADD, x[1], val(c, w[offset_at], 1));
	}
	args[k++] = handle;
	args[k++] = vector_of(c, AIR_T_I2, 2, x);
	if (v->shape == 7)
		args[k++] = val(c, w[4], 2);
	args[k++] = (mask & 2) ? val(c, w[6], 0) : air_i32(m, 0);
	got = air_call(m, v->shape == 7 ? (v->is_float ? AIR_FN_READ_ARRAY : AIR_FN_READ_ARRAY_UINT)
			: v->is_float ? AIR_FN_READ : AIR_FN_READ_UINT, args, k);
	for (k = 0; k < n; k++)
		c->pool[out + k] = air_extract(m, got, k);
}

static void image_sample(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	air_ref handle = 0, sampler = 0, args[8], got;
	const spvg_var *v = image_of(c, w[3], &handle, &sampler);
	const uint32_t out = result(c, w[1], w[2]);
	const unsigned n = type_of(c, w[1])->scalars;
	unsigned k = 0;
	if (!SPVG_OK(c) || !sampler || !v->is_float || count != 7 || w[5] != 2) /* a level alone */
	{
		SPVG_REFUSE(c);
		return;
	}
	args[k++] = handle;
	args[k++] = sampler;
	args[k++] = coordinates(c, w[4], AIR_T_F2);
	if (v->shape == 7)
	{
		/* (the layer, to the nearest there is, as Vulkan takes it) */
		air_ref layer = val(c, w[4], 2);
		layer = air_call(m, AIR_FN_RINT, &layer, 1);
		args[k++] = air_convert(m, AIR_FN_U32_OF_F32, layer);
	}
	args[k++] = air_i1(m, 1);         /* (Apple's compiler has never written another) */
	args[k++] = air_zero(m, AIR_T_I2);
	args[k++] = air_i1(m, 1);
	args[k++] = val(c, w[6], 0);
	if (id_of(c, w[3])->b == SPVG_ANY_TEXTURE)
	{
		/* One of an array of them, chosen as the shader runs: a case of a
		 * switch for each. (The whole SIMD group takes one: what chooses it
		 * is the same for all of it.) */
		const unsigned fn = v->shape == 7 ? AIR_FN_SAMPLE_ARRAY : AIR_FN_SAMPLE;
		const unsigned many = type_of(c, v->type)->n, first = air_block(m) + 1;
		air_ref each[32];
		uint32_t list;
		unsigned i;
		air_switch(m, id_of(c, w[3])->scalars, first, many - 1, &list);
		for (i = 1; i < many; i++)
			air_switch_case(m, list, i - 1, (int32_t)i, first + i);
		for (i = 0; i < many; i++)
		{
			args[0] = c->pool[v->array_type + i];
			each[i] = air_call(m, fn, args, k);
			air_br(m, first + many);
		}
		got = air_phi_list(m, AIR_T_F4, many, &list);
		for (i = 0; i < many; i++)
			air_phi_from(m, list, i, each[i], first + i);
	}
	else
		got = air_call(m, v->shape == 7 ? AIR_FN_SAMPLE_ARRAY : AIR_FN_SAMPLE, args, k);
	for (k = 0; k < n; k++)
		c->pool[out + k] = air_extract(m, got, k);
}

static void image_write(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	air_ref handle = 0, args[5], x[4];
	const spvg_var *v = image_of(c, w[1], &handle, NULL);
	unsigned k, n = 0;
	if (!SPVG_OK(c) || count != 4 || type_of(c, id_of(c, w[3])->type)->scalars != 4 || (v->shape == 7 && !v->is_float))
	{
		SPVG_REFUSE(c);
		return;
	}
	for (k = 0; k < 4; k++)
		x[k] = val(c, w[3], k);
	args[n++] = handle;
	args[n++] = coordinates(c, w[2], AIR_T_I2);
	if (v->shape == 7)
		args[n++] = val(c, w[2], 2);
	args[n++] = vector_of(c, v->is_float ? AIR_T_F4 : AIR_T_I4, 4, x);
	args[n++] = air_i32(m, 0);
	air_call(m, v->shape == 7 ? AIR_FN_WRITE_ARRAY : v->is_float ? AIR_FN_WRITE : AIR_FN_WRITE_UINT, args, n);
}

/* ---- the function ---- */

/* OpControlBarrier, OpMemoryBarrier. Metal has only the first until 3.2,
 * and every thread of the group has to come by it: the second is that one
 * where the group is one thread, and otherwise left out (spvg_air.h). */
static void barrier(spvg_ctx *c, unsigned op, const uint32_t *w)
{
	const uint32_t semantics = const_of(c, w[op == 224 ? 3 : 2]);
	const int memory = ((semantics & 0x40u) ? AIR_MEM_DEVICE : 0) | ((semantics & 0x100u) ? AIR_MEM_SHARED : 0)
		| ((semantics & 0x800u) ? AIR_MEM_TEXTURE : 0);
	const int alone = c->local_size[0] == 1 && c->local_size[1] == 1 && c->local_size[2] == 1;
	if (c->stage != 5 || (op == 224 && const_of(c, w[1]) != 2))
		SPVG_REFUSE(c);
	else if (op == 224 || (memory && alone))
		air_barrier(SPVG_MODULE(c), memory);
}

static void atomic(spvg_ctx *c, unsigned op, const uint32_t *w)
{
	air_module *m = SPVG_MODULE(c);
	spvg_ptr whole;
	const spvg_ptr *p = ptr_of(c, w[3], &whole);
	const uint32_t out = result(c, w[1], w[2]);
	const unsigned what = SPVG_OK(c) ? c->vars[p->var].what : 0;
	const int shared = what == SPVG_V_SHARED;
	unsigned cls, fn = AIR_FN_COUNT;
	switch (op)
	{
		case 229: fn = shared ? AIR_FN_SHARED_XCHG : AIR_FN_ATOMIC_XCHG; break;
		case 234: fn = shared ? AIR_FN_SHARED_ADD : AIR_FN_ATOMIC_ADD; break;
		case 237: fn = shared ? AIR_FN_SHARED_MIN : AIR_FN_ATOMIC_MIN; break;
		case 239: fn = shared ? AIR_FN_SHARED_MAX : AIR_FN_ATOMIC_MAX; break;
		case 240: fn = shared ? AIR_FN_SHARED_AND : AIR_FN_ATOMIC_AND; break;
		case 241: fn = shared ? AIR_FN_SHARED_OR : AIR_FN_ATOMIC_OR; break;
		case 242: fn = shared ? AIR_FN_SHARED_XOR : AIR_FN_ATOMIC_XOR; break;
		default: break;
	}
	if (fn != AIR_FN_COUNT && (what == SPVG_V_RAW_BUFFER || shared))
	{
		const air_ref at = word_at(c, p, 0, &cls);
		if (cls != SPVG_C_SINT && cls != SPVG_C_UINT)
			SPVG_REFUSE(c);
		else
			c->pool[out] = air_atomic(m, fn, at, val(c, w[6], 0));
	}
	else
		SPVG_REFUSE(c);
}

/* a composite's scalar its indices name, and the type there */
static unsigned first_of(spvg_ctx *c, uint32_t *type, const uint32_t *w, unsigned at, unsigned count)
{
	unsigned first = 0;
	for (; at < count && SPVG_OK(c); at++)
	{
		const spvg_id *t = type_of(c, *type);
		unsigned j;
		if (t->tkind == SPVG_T_VECTOR || t->tkind == SPVG_T_ARRAY)
		{
			first += w[at] * (t->tkind == SPVG_T_VECTOR ? 1 : type_of(c, t->a)->scalars);
			*type = t->a;
		}
		else if (t->tkind == SPVG_T_STRUCT && w[at] < t->n)
		{
			for (j = 0; j < w[at]; j++)
				first += type_of(c, c->members[t->b + j].type)->scalars;
			*type = c->members[t->b + w[at]].type;
		}
		else
			SPVG_REFUSE(c);
	}
	return first;
}

static void phi(spvg_ctx *c, const uint32_t *w, unsigned count, unsigned word, unsigned block)
{
	/* one for each scalar, its values named once all exist: a value for
	 * every way from a block to this one (a switch may have several) */
	const unsigned n = type_of(c, w[1])->scalars;
	const uint32_t out = result(c, w[1], w[2]);
	const uint32_t lists = pool_take(c, n);
	unsigned k, i, from = 0;
	if (!SPVG_OK(c) || c->n_phis >= SPVG_MAX_PHIS)
	{
		SPVG_REFUSE(c);
		return;
	}
	for (i = 3; i + 1 < count; i += 2)
		from += ways(c, block_at(c, w[i + 1]), block);
	for (k = 0; k < n; k++)
		c->pool[out + k] = air_phi_list(SPVG_MODULE(c), air_type_of(scalar_at(c, w[1], k, NULL)), from, &c->pool[lists + k]);
	c->phis[c->n_phis].word = word;
	c->phis[c->n_phis].block = block;
	c->phis[c->n_phis++].first = lists;
}

/* ---- what a subgroup, here a SIMD group, says together ---- */

/* the bits of the lanes before this one, in the 32 of @word's */
static air_ref lanes_before(spvg_ctx *c, air_ref lane, unsigned word)
{
	air_module *m = SPVG_MODULE(c);
	const air_ref top = air_cmp(m, AIR_ICMP_UGE, lane, air_i32(m, 32));
	const air_ref some = air_binop(m, AIR_SUB, air_binop(m, AIR_SHL, air_i32(m, 1),
		air_binop(m, AIR_AND, lane, air_i32(m, 31))), air_i32(m, 1));
	return word ? air_select(m, top, some, air_i32(m, 0)) : air_select(m, top, air_i32(m, -1), some);
}

static air_ref lane_of(spvg_ctx *c)
{
	unsigned i;
	for (i = 0; i < c->n_vars; i++)
		if (c->vars[i].what == SPVG_V_INPUT && c->vars[i].used && c->deco[c->vars[i].id].builtin == 41)
			return c->vars[i].handle;
	SPVG_REFUSE(c); /* (a shader that counts the lanes before it asks for its own) */
	return 0;
}

static void subgroup(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned n = type_of(c, w[1])->scalars;
	const uint32_t out = result(c, w[1], w[2]);
	const air_ref low = air_i32(m, 31);
	air_ref args[2], r = 0;
	unsigned k;
	if (c->stage != 5 || const_of(c, w[3]) != 3 || count < 4)
	{
		SPVG_REFUSE(c);
		return;
	}
	c->flags |= SPVG_USES_SIMD;
	switch (op)
	{
		case 333: c->pool[out] = air_call(m, AIR_FN_SIMD_IS_FIRST, NULL, 0); return;
		case 334: case 335: /* All, Any */
			args[0] = val(c, w[4], 0);
			c->pool[out] = air_call(m, op == 334 ? AIR_FN_SIMD_ALL : AIR_FN_SIMD_ANY, args, 1);
			return;
		case 339: /* Ballot: four words, a bit for each lane */
			args[0] = val(c, w[4], 0);
			r = air_call(m, AIR_FN_SIMD_BALLOT, args, 1);
			c->pool[out] = air_cast(m, AIR_TRUNC, r, AIR_T_I32);
			c->pool[out + 1] = (c->flags & SPVG_WIDE_SIMD) ? air_cast(m, AIR_TRUNC, air_binop(m, AIR_LSHR, r, air_i64(m, 32)),
				AIR_T_I32) : air_i32(m, 0);
			c->pool[out + 2] = c->pool[out + 3] = air_i32(m, 0);
			return;
		case 341: /* BallotBitExtract */
		{
			const air_ref lane = val(c, w[5], 0);
			r = val(c, w[4], 0);
			if (c->flags & SPVG_WIDE_SIMD)
				r = air_select(m, air_cmp(m, AIR_ICMP_UGE, lane, air_i32(m, 32)), val(c, w[4], 1), r);
			r = air_binop(m, AIR_LSHR, r, air_binop(m, AIR_AND, lane, low));
			c->pool[out] = air_cmp(m, AIR_ICMP_NE, air_binop(m, AIR_AND, r, air_i32(m, 1)), air_i32(m, 0));
			return;
		}
		case 342: /* BallotBitCount: of all (0), or of the lanes before this one (2) */
			for (k = 0; k < ((c->flags & SPVG_WIDE_SIMD) ? 2u : 1u) && SPVG_OK(c); k++)
			{
				air_ref x = val(c, w[5], k);
				if (w[4] == 2)
					x = air_binop(m, AIR_AND, x, lanes_before(c, lane_of(c), k));
				else if (w[4])
					SPVG_REFUSE(c);
				x = air_call(m, AIR_FN_POPCOUNT, &x, 1);
				r = k ? air_binop(m, AIR_ADD, r, x) : x;
			}
			c->pool[out] = r;
			return;
		case 343: /* BallotFindLSB (of some) */
			args[0] = val(c, w[4], 0);
			args[1] = air_i1(m, 0);
			r = air_call(m, AIR_FN_CTZ, args, 2);
			if (c->flags & SPVG_WIDE_SIMD)
			{
				air_ref high;
				args[0] = val(c, w[4], 1);
				high = air_binop(m, AIR_ADD, air_call(m, AIR_FN_CTZ, args, 2), air_i32(m, 32));
				r = air_select(m, air_cmp(m, AIR_ICMP_EQ, val(c, w[4], 0), air_i32(m, 0)), high, r);
			}
			c->pool[out] = r;
			return;
		case 338: case 345: case 346: /* BroadcastFirst, Shuffle, ShuffleXor: each scalar's bits */
		{
			air_ref lane = 0;
			if (op != 338)
			{
				lane = val(c, w[5], 0);
				if (op == 346)
					lane = air_binop(m, AIR_XOR, lane, lane_of(c));
				/* (Metal's has to be one there is) */
				lane = air_cast(m, AIR_TRUNC, air_binop(m, AIR_AND, lane, air_i32(m, (c->flags & SPVG_WIDE_SIMD) ? 63 : 31)),
					AIR_T_I16);
			}
			for (k = 0; k < n && SPVG_OK(c); k++)
			{
				const unsigned cls = scalar_at(c, w[1], k, NULL);
				args[0] = to_bits(c, val(c, w[4], k), cls);
				args[1] = lane;
				r = air_call(m, op == 338 ? AIR_FN_SIMD_BROADCAST_FIRST : AIR_FN_SIMD_SHUFFLE, args, op == 338 ? 1 : 2);
				c->pool[out + k] = from_bits(c, r, cls);
			}
			return;
		}
		default: break;
	}
	SPVG_REFUSE(c);
}

static void local_variable(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	spvg_id *e = id_of(c, w[2]);
	spvg_var *v;
	if (c->n_vars >= SPVG_MAX_VARS || count > 4 || w[3] != SPVG_SC_FUNCTION)
	{
		SPVG_REFUSE(c);
		return;
	}
	v = &c->vars[c->n_vars];
	memset(v, 0, sizeof(*v));
	v->id = w[2];
	v->type = type_of(c, w[1])->a;
	v->what = SPVG_V_LOCAL;
	v->array_type = air_array_type(m, AIR_T_I32, type_of(c, v->type)->scalars);
	v->handle = air_alloca(m, v->array_type);
	e->kind = SPVG_K_VAR;
	e->type = w[1];
	e->sc = SPVG_SC_FUNCTION;
	e->a = c->n_vars++;
}

/* what makes a value of its operands, scalar by scalar */
static void arithmetic(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned n = type_of(c, w[1])->scalars;
	const uint32_t out = result(c, w[1], w[2]);
	unsigned k;
	for (k = 0; k < n && SPVG_OK(c); k++)
	{
		const unsigned cls = scalar_at(c, w[1], k, NULL);
		const unsigned was = count > 3 ? type_of(c, id_of(c, w[3])->type)->scalar : 0;
		air_ref a = count > 3 ? operand(c, w[3], k) : 0;
		air_ref b = count > 4 ? operand(c, w[4], k) : 0;
		air_ref r;
		if (SPVG_C_BITS(was) < 32)
		{
			/* of fewer than 32 bits: as the operation has them, whatever
			 * their type says */
			const unsigned to_signed = op == 114 || op == 111 || op == 135 || op == 136 || op == 138 || op == 139 || op == 173
				|| op == 175 || op == 177 || op == 179 || op == 195;
			const unsigned to_unsigned = op == 113 || op == 112 || op == 134 || op == 137 || op == 170 || op == 171 || op == 172
				|| op == 174 || op == 176 || op == 178 || op == 194;
			const unsigned other = count > 4 ? type_of(c, id_of(c, w[4])->type)->scalar : was;
			const unsigned as = (SPVG_C_BITS(was) == 8 ? SPVG_C_S8 : SPVG_C_S16) + !to_signed;
			if (op >= 202 || op == 169 || op == 86)
				SPVG_REFUSE(c);
			if (to_signed || to_unsigned)
			{
				if (was != as)
					a = extended(c, a, as);
				if (count > 4 && other != as && op != 194 && op != 195)
					b = extended(c, b, as);
			}
		}
		switch (op)
		{
			case 124: /* Bitcast: between integers the same bits */
			{
				const unsigned from = scalar_at(c, id_of(c, w[3])->type, k, NULL);
				if (SPVG_C_BITS(from) != SPVG_C_BITS(cls) || type_of(c, id_of(c, w[3])->type)->scalars != n)
					SPVG_REFUSE(c);
				r = (from == SPVG_C_FLOAT) == (cls == SPVG_C_FLOAT) ? a : air_cast(m, AIR_BITCAST, a, air_type_of(cls));
				break;
			}
			case 113: case 114: r = a; break; /* UConvert, SConvert */
			case 110: r = air_convert(m, AIR_FN_S32_OF_F32, a); break;
			case 109: r = air_convert(m, AIR_FN_U32_OF_F32, a); break;
			case 111: r = air_convert(m, AIR_FN_F32_OF_S32, a); break;
			case 112: r = air_convert(m, AIR_FN_F32_OF_U32, a); break;
			case 126: r = air_binop(m, AIR_SUB, air_i32(m, 0), a); break;
			/* (LLVM numbers its operators on floats as those on integers) */
			case 128: case 129: r = air_binop(m, AIR_ADD, a, b); break;
			case 130: case 131: r = air_binop(m, AIR_SUB, a, b); break;
			case 132: case 133: case 142: r = air_binop(m, AIR_MUL, a, b); break;
			case 134: r = air_binop(m, AIR_UDIV, a, b); break;
			case 135: case 136: r = air_binop(m, AIR_SDIV, a, b); break;
			case 137: r = air_binop(m, AIR_UREM, a, b); break;
			case 138: r = air_binop(m, AIR_SREM, a, b); break;
			case 139: /* SMod: of @b's sign */
			{
				const air_ref zero = air_i32(m, 0);
				r = air_binop(m, AIR_SREM, a, b);
				r = air_binop(m, AIR_ADD, r, air_select(m, air_binop(m, AIR_AND, air_cmp(m, AIR_ICMP_NE, r, zero),
					air_cmp(m, AIR_ICMP_SLT, air_binop(m, AIR_XOR, r, b), zero)), b, zero));
				break;
			}
			case 156: r = air_cmp(m, AIR_FCMP_UNO, a, a); break; /* IsNan */
			case 157: /* IsInf */
				r = air_cmp(m, AIR_ICMP_EQ, air_binop(m, AIR_AND, air_cast(m, AIR_BITCAST, a, AIR_T_I32),
					air_i32(m, 0x7fffffff)), air_i32(m, 0x7f800000));
				break;
			case 201: r = insert_bits(c, a, b, w[5], w[6], k); break;
			case 127: r = air_binop(m, AIR_SUB, air_f32(m, 0x80000000u), a); break;
			case 209: /* OpFwidth: |ddx| + |ddy| */
			{
				air_ref along[2];
				along[0] = air_call(m, AIR_FN_DFDX, &a, 1);
				along[1] = air_call(m, AIR_FN_DFDY, &a, 1);
				along[0] = air_call(m, AIR_FN_FABS, &along[0], 1);
				along[1] = air_call(m, AIR_FN_FABS, &along[1], 1);
				r = air_binop(m, AIR_ADD, along[0], along[1]);
				break;
			}
			case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189:
			case 190: case 191:
			{
				/* FOrdEqual to FUnordGreaterThanEqual, as LLVM's fcmp numbers them */
				static const uint8_t predicate[12] = { 1, 9, 6, 14, 4, 12, 2, 10, 5, 13, 3, 11 };
				r = air_cmp(m, predicate[op - 180], a, b);
				break;
			}
			case 164: case 170: r = air_cmp(m, AIR_ICMP_EQ, a, b); break;
			case 165: case 171: r = air_cmp(m, AIR_ICMP_NE, a, b); break;
			case 166: case 197: r = air_binop(m, AIR_OR, a, b); break;
			case 167: case 199: r = air_binop(m, AIR_AND, a, b); break;
			case 198: r = air_binop(m, AIR_XOR, a, b); break;
			case 168: r = air_binop(m, AIR_XOR, a, air_i1(m, 1)); break;
			case 200: r = air_binop(m, AIR_XOR, a, air_i32(m, -1)); break;
			case 169: r = air_select(m, a, b, operand(c, w[5], k)); break;
			case 172: r = air_cmp(m, AIR_ICMP_UGT, a, b); break;
			case 173: r = air_cmp(m, AIR_ICMP_SGT, a, b); break;
			case 174: r = air_cmp(m, AIR_ICMP_UGE, a, b); break;
			case 175: r = air_cmp(m, AIR_ICMP_SGE, a, b); break;
			case 176: r = air_cmp(m, AIR_ICMP_ULT, a, b); break;
			case 177: r = air_cmp(m, AIR_ICMP_SLT, a, b); break;
			case 178: r = air_cmp(m, AIR_ICMP_ULE, a, b); break;
			case 179: r = air_cmp(m, AIR_ICMP_SLE, a, b); break;
			case 194: r = shift(c, AIR_LSHR, a, w[4], k); break;
			case 195: r = shift(c, AIR_ASHR, a, w[4], k); break;
			case 196: r = shift(c, AIR_SHL, a, w[4], k); break;
			case 202: r = bit_field(c, 1, a, w[4], w[5], k); break;
			case 203: r = bit_field(c, 0, a, w[4], w[5], k); break;
			case 205: r = air_call(m, AIR_FN_POPCOUNT, &a, 1); break;
			default:
				SPVG_REFUSE(c);
				return;
		}
		c->pool[out + k] = extended(c, r, cls);
	}
}

/* what makes one of its operands' scalars as they are, or all of them
 * together; 0 for any other */
static int composite(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count)
{
	air_module *m = SPVG_MODULE(c);
	const unsigned n = type_of(c, w[1])->scalars;
	uint32_t out;
	unsigned k, i;
	switch (op)
	{
		case 1: /* Undef */
			out = result(c, w[1], w[2]);
			for (k = 0; k < n; k++)
				c->pool[out + k] = air_undef(m, air_type_of(scalar_at(c, w[1], k, NULL)));
			return 1;
		case 80: /* CompositeConstruct */
			out = result(c, w[1], w[2]);
			for (i = 3, k = 0; i < count && SPVG_OK(c); i++)
			{
				const unsigned each = type_of(c, id_of(c, w[i])->type)->scalars;
				unsigned j;
				for (j = 0; j < each && k < n; j++)
					c->pool[out + k++] = val(c, w[i], j);
			}
			if (k != n)
				SPVG_REFUSE(c);
			return 1;
		case 81: /* CompositeExtract */
		{
			uint32_t type = id_of(c, w[3])->type;
			const unsigned first = first_of(c, &type, w, 4, count);
			out = result(c, w[1], w[2]);
			for (k = 0; k < n && SPVG_OK(c); k++)
				c->pool[out + k] = val(c, w[3], first + k);
			return 1;
		}
		case 82: /* CompositeInsert */
		{
			uint32_t type = id_of(c, w[4])->type;
			const unsigned first = first_of(c, &type, w, 5, count), part = SPVG_OK(c) ? type_of(c, type)->scalars : 0;
			out = result(c, w[1], w[2]);
			for (k = 0; k < n && SPVG_OK(c); k++)
				c->pool[out + k] = k >= first && k < first + part ? val(c, w[3], k - first) : val(c, w[4], k);
			return 1;
		}
		case 79: /* VectorShuffle */
		{
			const unsigned left = type_of(c, id_of(c, w[3])->type)->scalars;
			out = result(c, w[1], w[2]);
			for (k = 0; k < n && SPVG_OK(c); k++)
				c->pool[out + k] = w[5 + k] == 0xffffffffu ? air_undef(m, air_type_of(type_of(c, w[1])->scalar))
					: w[5 + k] < left ? val(c, w[3], w[5 + k]) : val(c, w[4], w[5 + k] - left);
			return 1;
		}
		case 150: /* ISubBorrow: the differences, then the borrows */
			out = result(c, w[1], w[2]);
			for (k = 0; k < n / 2 && SPVG_OK(c); k++)
			{
				const air_ref a = operand(c, w[3], k), b = operand(c, w[4], k);
				c->pool[out + k] = air_binop(m, AIR_SUB, a, b);
				c->pool[out + n / 2 + k] = air_cast(m, AIR_ZEXT, air_cmp(m, AIR_ICMP_ULT, a, b), AIR_T_I32);
			}
			return 1;
		case 149: /* IAddCarry: the sums, then the carries */
			out = result(c, w[1], w[2]);
			for (k = 0; k < n / 2 && SPVG_OK(c); k++)
			{
				const air_ref a = operand(c, w[3], k), sum = air_binop(m, AIR_ADD, a, operand(c, w[4], k));
				c->pool[out + k] = sum;
				c->pool[out + n / 2 + k] = air_cast(m, AIR_ZEXT, air_cmp(m, AIR_ICMP_ULT, sum, a), AIR_T_I32);
			}
			return 1;
		case 151: case 152: /* UMulExtended, SMulExtended: the low words, then the high */
			out = result(c, w[1], w[2]);
			for (k = 0; k < n / 2 && SPVG_OK(c); k++)
			{
				const air_ref a = operand(c, w[3], k), b = operand(c, w[4], k);
				air_ref high = mul_high_unsigned(c, a, b);
				if (op == 152)
				{
					/* signed from unsigned: less b where a is negative, less a where b is */
					const air_ref zero = air_i32(m, 0);
					high = air_binop(m, AIR_SUB, high, air_select(m, air_cmp(m, AIR_ICMP_SLT, a, zero), b, zero));
					high = air_binop(m, AIR_SUB, high, air_select(m, air_cmp(m, AIR_ICMP_SLT, b, zero), a, zero));
				}
				c->pool[out + k] = air_binop(m, AIR_MUL, a, b);
				c->pool[out + n / 2 + k] = high;
			}
			return 1;
		case 148: /* Dot */
		case 154: case 155: /* Any, All */
		{
			const unsigned from = type_of(c, id_of(c, w[3])->type)->scalars;
			air_ref r = 0;
			out = result(c, w[1], w[2]);
			for (k = 0; k < from && SPVG_OK(c); k++)
			{
				const air_ref x = op == 148 ? air_binop(m, AIR_MUL, val(c, w[3], k), val(c, w[4], k)) : val(c, w[3], k);
				r = !k ? x : air_binop(m, op == 148 ? AIR_ADD : op == 154 ? AIR_OR : AIR_AND, r, x);
			}
			if (SPVG_OK(c))
				c->pool[out] = r;
			return 1;
		}
		default: break;
	}
	return 0;
}

static void instruction(spvg_ctx *c, const uint32_t *w, unsigned op, unsigned count, unsigned word, unsigned block,
		const spvg_air_texel *texels, unsigned n_texels)
{
	air_module *m = SPVG_MODULE(c);
	spvg_ptr whole;
	uint32_t list;
	unsigned k;

	switch (op)
	{
		case 248: case 246: case 247: /* Label, LoopMerge, SelectionMerge */
		case 8: case 317: /* Line, NoLine */
			return;
		case 59: local_variable(c, w, count); return;
		case 65: case 66: access_chain(c, w, count); return;
		case 61: /* Load */
		{
			const spvg_id *from = id_of(c, w[3]);
			spvg_id *e = id_of(c, w[2]);
			if (from->kind == SPVG_K_IMAGE)
			{
				same_image(c, w[1], w[2], w[3]);
				return;
			}
			if (from->kind == SPVG_K_VAR && (c->vars[from->a].what == SPVG_V_IMAGE || c->vars[from->a].what == SPVG_V_SAMPLER))
			{
				e->kind = c->vars[from->a].what == SPVG_V_IMAGE ? SPVG_K_IMAGE : SPVG_K_SAMPLER;
				e->type = w[1];
				e->a = from->a;
				e->b = e->n = 0;
				return;
			}
			list = result(c, w[1], w[2]);
			load(c, ptr_of(c, w[3], &whole), type_of(c, w[1])->scalars, list);
			return;
		}
		case 62: store(c, ptr_of(c, w[1], &whole), w[2]); return;
		case 100: same_image(c, w[1], w[2], w[3]); return; /* a sampled image's image */
		case 86: /* SampledImage: an image and a sampler */
			if (id_of(c, w[4])->kind != SPVG_K_SAMPLER)
			{
				SPVG_REFUSE(c);
				return;
			}
			same_image(c, w[1], w[2], w[3]);
			id_of(c, w[2])->n = id_of(c, w[4])->a + 1;
			return;
		case 95: image_fetch(c, w, count, texels, n_texels); return;
		case 88: image_sample(c, w, count); return;
		case 99: image_write(c, w, count); return;
		case 229: case 234: case 237: case 239: case 240: case 241: case 242: atomic(c, op, w); return;
		case 333: case 334: case 335: case 338: case 339: case 341: case 342: case 343: case 345: case 346:
			subgroup(c, w, op, count);
			return;
		case 224: case 225: barrier(c, op, w); return;
		case 245: phi(c, w, count, word, block); return;
		case 249: air_br(m, block_of(c, w[1])); return;
		case 250:
			if (id_of(c, w[1])->kind == SPVG_K_CONST)
				air_br(m, block_of(c, c->pool[id_of(c, w[1])->a] ? w[2] : w[3]));
			else
				air_br_if(m, val(c, w[1], 0), block_of(c, w[2]), block_of(c, w[3]));
			return;
		case 251: /* Switch */
			if (id_of(c, w[1])->kind == SPVG_K_CONST)
			{
				uint32_t to = w[2];
				for (k = 3; k + 1 < count; k += 2)
					if (w[k] == c->pool[id_of(c, w[1])->a])
					{
						to = w[k + 1];
						break;
					}
				air_br(m, block_of(c, to));
				return;
			}
			air_switch(m, val(c, w[1], 0), block_of(c, w[2]), (count - 3) / 2, &list);
			for (k = 3; k + 1 < count; k += 2)
				air_switch_case(m, list, (k - 3) / 2, (int32_t)w[k], block_of(c, w[k + 1]));
			return;
		case 252: /* Kill */
			if (c->stage != 4)
			{
				SPVG_REFUSE(c);
				return;
			}
			air_call(m, AIR_FN_DISCARD, NULL, 0);
			give_results(c, 1);
			return;
		case 253: give_results(c, 0); return;
		case 255: air_unreachable(m); return;
		case 12: ext_inst(c, w, count); return;
		default: break;
	}
	if (count < 3)
		SPVG_REFUSE(c);
	else if (id_of(c, w[2])->kind == SPVG_K_CONST) /* (find_blocks made it one) */
		return;
	else if (!composite(c, w, op, count))
		arithmetic(c, w, op, count);
}

int spvg_air_from_spirv(void *scratch, const uint32_t *words, unsigned count, int system, unsigned simd_width,
		const spvg_spec *specs, unsigned n_specs, const spvg_air_texel *texels, unsigned n_texels,
		spvg_air_info *info, air_blob *out)
{
	spvg_ctx *c = (spvg_ctx*)scratch;
	air_module *m = SPVG_MODULE(c);
	unsigned at, i, b;

	memset(info, 0, sizeof(*info));
	memset(c, 0, offsetof(spvg_ctx, ids));
	c->w = words;
	c->n = count;
	c->specs = specs;
	c->n_specs = n_specs;
	c->stage = 5;
	if (count < 6 || words[0] != 0x07230203u || words[3] > SPVG_MAX_IDS)
	{
		SPVG_REFUSE(c);
		return -1;
	}
	c->bound = words[3];
	memset(c->ids, 0, c->bound * sizeof(c->ids[0]));
	memset(c->deco, 0, c->bound * sizeof(c->deco[0]));
	c->local_size[0] = c->local_size[1] = c->local_size[2] = 1;

	read_head(c);
	if (!SPVG_OK(c))
		return -1;
	find_blocks(c);
	if (!SPVG_OK(c))
		return -1;
	c->flags = simd_width > 32 ? SPVG_WIDE_SIMD : 0;
	air_begin(m, (int)c->stage, system);
	if (c->group_size_id)
	{
		const spvg_id *e = id_of(c, c->group_size_id);
		if (e->kind != SPVG_K_CONST || type_of(c, e->type)->scalars != 3)
			SPVG_REFUSE(c);
		else
			memcpy(c->local_size, &c->pool[e->a], sizeof(c->local_size));
	}
	info->stage = c->stage;
	memcpy(info->local_size, c->local_size, sizeof(info->local_size));
	declare(c, info);

	for (b = 0; b < c->n_blocks; b++)
		for (at = c->blocks[b].first; c->blocks[b].there && at <= c->blocks[b].last && SPVG_OK(c); at += c->w[at] >> 16)
		{
			c->at_op = c->w[at] & 0xffffu;
			if (c->at_op == 245 && id_of(c, c->w[at + 2])->kind == SPVG_K_CONST)
				continue;
			instruction(c, &c->w[at], c->at_op, c->w[at] >> 16, at, b, texels, n_texels);
		}
	/* each phi's values, now that every value exists */
	for (i = 0; i < c->n_phis && SPVG_OK(c); i++)
	{
		const uint32_t *w = &c->w[c->phis[i].word];
		const unsigned n = type_of(c, w[1])->scalars, pairs = ((w[0] >> 16) - 3) / 2;
		unsigned k, j, entry = 0;
		c->at_op = 245;
		for (j = 0; j < pairs && SPVG_OK(c); j++)
		{
			unsigned way = ways(c, block_at(c, w[4 + 2 * j]), c->phis[i].block);
			for (; way && SPVG_OK(c); way--, entry++)
				for (k = 0; k < n && SPVG_OK(c); k++)
					air_phi_from(m, c->pool[c->phis[i].first + k], entry, val(c, w[3 + 2 * j], k),
						block_of(c, w[4 + 2 * j]) + c->blocks[block_at(c, w[4 + 2 * j])].added);
		}
	}
	if (!SPVG_OK(c))
		return -1;
	info->uses_simd = (c->flags & SPVG_USES_SIMD) != 0;
	if (air_finish(m, out))
	{
		SPVG_REFUSE(c);
		return -1;
	}
	return 0;
}
