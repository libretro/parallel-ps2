/* SPDX-License-Identifier: LGPL-3.0+ */

#ifndef PGS_SPV_MODULE_H_
#define PGS_SPV_MODULE_H_

/* A SPIR-V module of one function in SSA form, as pgs_spv_air.c reads it
 * before it writes AIR: ids, types, constants (the specialization constants
 * folded), variables, pointers, and the blocks there is a way to. For that
 * file to include. MSVC C89. After parallel-n64's spvg_module.h.
 *
 * What it does not know makes it refuse (SPVG_REFUSE), and the source line
 * and the SPIR-V opcode it was at are kept. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>


#define SPVG_MAX_IDS      65536
#define SPVG_MAX_POOL     (1u << 20)
#define SPVG_MAX_MEMBERS  4096
#define SPVG_MAX_VARS     128
#define SPVG_MAX_PTRS     16384
#define SPVG_MAX_PHIS     8192
#define SPVG_MAX_OFFSETS  4096
#define SPVG_MAX_BLOCKS   8192

enum
{
	SPVG_K_NONE = 0, SPVG_K_TYPE, SPVG_K_CONST, SPVG_K_VAR, SPVG_K_VALUE, SPVG_K_PTR, SPVG_K_LABEL,
	SPVG_K_IMPORT, SPVG_K_IMAGE, SPVG_K_SAMPLER
};
enum
{
	SPVG_T_VOID = 0, SPVG_T_BOOL, SPVG_T_INT, SPVG_T_FLOAT, SPVG_T_VECTOR, SPVG_T_ARRAY, SPVG_T_RUNTIME_ARRAY,
	SPVG_T_STRUCT, SPVG_T_POINTER, SPVG_T_IMAGE, SPVG_T_SAMPLED_IMAGE, SPVG_T_SAMPLER, SPVG_T_FUNCTION
};
/* A scalar's class. One of fewer than 32 bits is 32 of them in a value, as
 * its class extends it, and only in memory its own size. */
enum { SPVG_C_FLOAT = 0, SPVG_C_SINT, SPVG_C_UINT, SPVG_C_BOOL, SPVG_C_S16, SPVG_C_U16, SPVG_C_S8, SPVG_C_U8 };
#define SPVG_C_BITS(cls)      ((cls) >= SPVG_C_S8 ? 8u : (cls) >= SPVG_C_S16 ? 16u : 32u)
#define SPVG_C_IS_SIGNED(cls) ((cls) == SPVG_C_SINT || (cls) == SPVG_C_S16 || (cls) == SPVG_C_S8)
/* storage classes, as SPIR-V numbers them */
enum
{
	SPVG_SC_UNIFORM_CONSTANT = 0, SPVG_SC_INPUT = 1, SPVG_SC_UNIFORM = 2, SPVG_SC_OUTPUT = 3, SPVG_SC_WORKGROUP = 4,
	SPVG_SC_FUNCTION = 7, SPVG_SC_PUSH_CONSTANT = 9, SPVG_SC_STORAGE_BUFFER = 12
};
/* what a variable is here */
enum
{
	SPVG_V_NONE = 0, SPVG_V_RAW_BUFFER, SPVG_V_CBUFFER, SPVG_V_LOCAL, SPVG_V_BUILTIN, SPVG_V_IMAGE,
	SPVG_V_IMAGES, /* an array of them */
	SPVG_V_SAMPLER,
	SPVG_V_SHARED, /* words the thread group shares */
	SPVG_V_INPUT   /* an element of a vertex or pixel shader's input signature */
};
/* what an output variable (a local until the function returns) is stored to */
enum { SPVG_OUT_NONE = 0, SPVG_OUT_ELEMENT, SPVG_OUT_POSITION };

typedef struct spvg_id
{
	uint8_t  kind;
	uint8_t  tkind;     /* a type's kind */
	uint8_t  scalar;    /* a type's scalar class, where all its scalars have one */
	uint8_t  sc;        /* a pointer type's storage class */
	uint32_t type;      /* a constant's, variable's, value's or pointer's type */
	uint32_t a;         /* type: element, pointee or sampled type; constant, value: its first
								* scalar in the pool; label: its block; variable, image: its variable;
								* pointer: its place in the pointer table */
	uint32_t n;         /* type: components, length or members */
	uint32_t scalars;   /* type: how many scalars it flattens to */
	uint32_t b;         /* array: its stride; struct: its first member; image: dimension,
								* sampled << 8 and arrayed << 16; an id not yet defined: the
								* variable it is loaded from, plus one (read_head) */
} spvg_id;

typedef struct spvg_deco
{
	uint16_t set, binding, builtin, spec;
	uint32_t stride;
	uint8_t  flags;     /* 1 set, 2 binding, 4 builtin, 8 spec id, 16 buffer block, 32 a struct
								* whose first member is the position, 64 location, 128 flat */
	uint8_t  location;
} spvg_deco;

typedef struct spvg_member
{
	uint32_t type, offset;
} spvg_member;

typedef struct spvg_var
{
	uint32_t id, type;  /* the type it points to */
	uint8_t  what, shape, is_float;
	uint8_t  output;    /* SPVG_OUT_* */
	uint8_t  sampled;   /* a sampler reads it */
	uint8_t  element;   /* its signature element */
	uint8_t  used;      /* something there is a way to names it */
	uint8_t  unit;      /* a buffer's places are in units of 1 << this bytes: its smallest scalar */
	uint8_t  constant;  /* a uniform buffer */
	uint16_t builtin;
	uint32_t handle;    /* a resource's handle; a local's array */
	uint32_t small_handle[2]; /* and as bytes, and as halves of words */
	uint32_t sampler;   /* a sampled image's sampler, or the sampler it is */
	unsigned array_type; /* an array of images: where in the pool its handles are */
} spvg_var;

typedef struct spvg_ptr
{
	uint32_t var, type, offset;
	uint32_t dynamic;
	uint8_t  has_dynamic;
} spvg_ptr;

typedef struct spvg_ctx
{
	const uint32_t *w;
	unsigned n;
	unsigned stage;               /* 0 vertex, 4 pixel, 5 compute */
	unsigned flags;
	uint32_t bound;
	int      refused_at;
	unsigned refused_op;
	unsigned at_op;
	const spvg_spec *specs;
	unsigned n_specs;
	uint32_t local_size[3];
	uint32_t group_size_id;       /* the constant decorated WorkgroupSize, or 0 */
	uint32_t glsl;
	unsigned code_begin, code_end;
	unsigned n_pool, n_members, n_vars, n_ptrs, n_phis, n_offsets, n_blocks;
	int      prologue_done;
	spvg_id  ids[SPVG_MAX_IDS];
	spvg_deco deco[SPVG_MAX_IDS];
	uint32_t pool[SPVG_MAX_POOL];
	spvg_member members[SPVG_MAX_MEMBERS];
	struct { uint32_t id, member, offset; } offsets[SPVG_MAX_OFFSETS];
	spvg_var vars[SPVG_MAX_VARS];
	spvg_ptr ptrs[SPVG_MAX_PTRS];
	struct { uint32_t word, first, block; } phis[SPVG_MAX_PHIS];
	/* a block: where its label is in the module and its last instruction,
	 * whether there is a way to it, its number then, and how many of the
	 * library's blocks it is more than one (for a texture chosen as the
	 * shader runs) */
	struct { uint32_t first, last; uint8_t there; uint32_t number, added; } blocks[SPVG_MAX_BLOCKS];
	/* the module being written follows */
} spvg_ctx;

/* spvg_ctx's flags: the shader has a SIMD group's functions; one may have
 * more than 32 lanes */
enum { SPVG_USES_SIMD = 1, SPVG_WIDE_SIMD = 2 };

#define SPVG_REFUSE(c) do { if (!(c)->refused_at) { (c)->refused_at = __LINE__; (c)->refused_op = (c)->at_op; } } while (0)
#define SPVG_OK(c)     (!(c)->refused_at)

/* ---- ids, types ---- */

static spvg_id *id_of(spvg_ctx *c, uint32_t id)
{
	if (id >= c->bound || id >= SPVG_MAX_IDS)
	{
		SPVG_REFUSE(c);
		return &c->ids[0];
	}
	return &c->ids[id];
}

static spvg_id *type_of(spvg_ctx *c, uint32_t id)
{
	spvg_id *t = id_of(c, id);
	if (t->kind != SPVG_K_TYPE)
	{
		SPVG_REFUSE(c);
		return &c->ids[0];
	}
	return t;
}

static uint32_t pool_take(spvg_ctx *c, unsigned count)
{
	uint32_t at = c->n_pool;
	if (c->n_pool + count > SPVG_MAX_POOL)
	{
		SPVG_REFUSE(c);
		return 0;
	}
	c->n_pool += count;
	return at;
}

/* The class of a type's scalar @k and where it is, in bytes, in a buffer
 * (@bytes NULL: not asked; the type then needs no layout). */
static unsigned scalar_at(spvg_ctx *c, uint32_t type, unsigned k, uint32_t *bytes)
{
	uint32_t at = 0;
	for (;;)
	{
		const spvg_id *t = type_of(c, type);
		unsigned i;
		if (!SPVG_OK(c))
			return SPVG_C_UINT;
		switch (t->tkind)
		{
			case SPVG_T_BOOL: case SPVG_T_INT: case SPVG_T_FLOAT:
				if (bytes)
					*bytes = at;
				return t->scalar;
			case SPVG_T_VECTOR:
				if (bytes)
					*bytes = at + SPVG_C_BITS(t->scalar) / 8 * k;
				return t->scalar;
			case SPVG_T_ARRAY:
			{
				const unsigned each = type_of(c, t->a)->scalars;
				if (!each)
				{
					SPVG_REFUSE(c);
					return SPVG_C_UINT;
				}
				at += (k / each) * t->b;
				k %= each;
				type = t->a;
				break;
			}
			case SPVG_T_STRUCT:
				for (i = 0; i < t->n; i++)
				{
					const unsigned each = type_of(c, c->members[t->b + i].type)->scalars;
					if (k < each)
						break;
					k -= each;
				}
				if (i == t->n)
				{
					SPVG_REFUSE(c);
					return SPVG_C_UINT;
				}
				at += c->members[t->b + i].offset;
				type = c->members[t->b + i].type;
				break;
			default:
				SPVG_REFUSE(c);
				return SPVG_C_UINT;
		}
	}
}

/* a constant's scalar 0, for what must be one: an array's length, a
 * struct's member */
static uint32_t const_of(spvg_ctx *c, uint32_t id)
{
	const spvg_id *e = id_of(c, id);
	if (e->kind != SPVG_K_CONST)
	{
		SPVG_REFUSE(c);
		return 0;
	}
	return c->pool[e->a];
}

/* a result: its scalars' places */
static uint32_t result(spvg_ctx *c, uint32_t type, uint32_t id)
{
	spvg_id *e = id_of(c, id);
	const unsigned count = type_of(c, type)->scalars;
	if (e->kind != SPVG_K_NONE)
		SPVG_REFUSE(c);
	e->kind = SPVG_K_VALUE;
	e->type = type;
	e->a = pool_take(c, count);
	return e->a;
}

/* ---- the module's head: types, constants, variables ---- */

static void define_type(spvg_ctx *c, uint32_t id, unsigned tkind, unsigned scalar, uint32_t a, uint32_t n, uint32_t scalars)
{
	spvg_id *t = id_of(c, id);
	t->kind = SPVG_K_TYPE;
	t->tkind = (uint8_t)tkind;
	t->scalar = (uint8_t)scalar;
	t->a = a;
	t->n = n;
	t->scalars = scalars;
}

static uint32_t define_const(spvg_ctx *c, uint32_t type, uint32_t id)
{
	spvg_id *e = id_of(c, id);
	e->kind = SPVG_K_CONST;
	e->type = type;
	e->a = pool_take(c, type_of(c, type)->scalars);
	return e->a;
}

static uint32_t spec_value(spvg_ctx *c, uint32_t id, uint32_t standard)
{
	unsigned i;
	if (id < SPVG_MAX_IDS && (c->deco[id].flags & 8))
		for (i = 0; i < c->n_specs; i++)
			if (c->specs[i].id == c->deco[id].spec)
				return c->specs[i].value;
	return standard;
}

/* OpSpecConstantOp, folded */
static void fold_spec_op(spvg_ctx *c, const uint32_t *w, unsigned count)
{
	const uint32_t at = define_const(c, w[1], w[2]);
	const spvg_id *t = type_of(c, w[1]);
	const unsigned op = w[3];
	unsigned k;
	if (!SPVG_OK(c))
		return;
	if (op == 81) /* CompositeExtract */
	{
		const spvg_id *from = id_of(c, w[4]);
		uint32_t type = from->type;
		unsigned first = 0, i;
		if (from->kind != SPVG_K_CONST)
		{
			SPVG_REFUSE(c);
			return;
		}
		for (i = 5; i < count; i++)
		{
			const spvg_id *ft = type_of(c, type);
			if (ft->tkind == SPVG_T_VECTOR)
			{
				first += w[i];
				type = ft->a;
			}
			else if (ft->tkind == SPVG_T_ARRAY)
			{
				first += w[i] * type_of(c, ft->a)->scalars;
				type = ft->a;
			}
			else
			{
				SPVG_REFUSE(c);
				return;
			}
		}
		for (k = 0; k < t->scalars; k++)
			c->pool[at + k] = c->pool[from->a + first + k];
		return;
	}
	for (k = 0; k < t->scalars; k++)
	{
		uint32_t x[3];
		unsigned i;
		x[0] = x[1] = x[2] = 0;
		for (i = 4; i < count && i < 7; i++)
		{
			const spvg_id *e = id_of(c, w[i]);
			if (e->kind != SPVG_K_CONST)
			{
				SPVG_REFUSE(c);
				return;
			}
			x[i - 4] = c->pool[e->a + (type_of(c, e->type)->scalars > 1 ? k : 0)];
		}
		switch (op)
		{
			case 128: x[0] = x[0] + x[1]; break;
			case 130: x[0] = x[0] - x[1]; break;
			case 132: x[0] = x[0] * x[1]; break;
			case 134: case 137: /* UDiv, UMod */
				if (!x[1])
				{
					SPVG_REFUSE(c);
					return;
				}
				x[0] = op == 134 ? x[0] / x[1] : x[0] % x[1];
				break;
			case 135: /* SDiv */
				if (!x[1] || ((int32_t)x[0] == (int32_t)0x80000000u && (int32_t)x[1] == -1))
				{
					SPVG_REFUSE(c);
					return;
				}
				x[0] = (uint32_t)((int32_t)x[0] / (int32_t)x[1]);
				break;
			case 194: x[0] = x[1] < 32 ? x[0] >> x[1] : 0; break;
			case 195: /* an arithmetic shift, whatever the compiler's is */
				if (x[1] >= 32)
					x[1] = 31;
				x[0] = (x[0] >> x[1]) | ((x[0] & 0x80000000u) && x[1] ? ~(uint32_t)0 << (32 - x[1]) : 0);
				break;
			case 196: x[0] = x[1] < 32 ? x[0] << x[1] : 0; break;
			case 197: x[0] |= x[1]; break;
			case 198: x[0] ^= x[1]; break;
			case 199: x[0] &= x[1]; break;
			case 200: x[0] = ~x[0]; break;
			case 126: x[0] = (uint32_t)0 - x[0]; break;
			case 166: x[0] = x[0] || x[1]; break;
			case 167: x[0] = x[0] && x[1]; break;
			case 168: x[0] = !x[0]; break;
			case 169: x[0] = x[0] ? x[1] : x[2]; break;
			case 164: case 170: x[0] = x[0] == x[1]; break;
			case 165: case 171: x[0] = x[0] != x[1]; break;
			case 172: x[0] = x[0] > x[1]; break;
			case 173: x[0] = (int32_t)x[0] > (int32_t)x[1]; break;
			case 174: x[0] = x[0] >= x[1]; break;
			case 175: x[0] = (int32_t)x[0] >= (int32_t)x[1]; break;
			case 176: x[0] = x[0] < x[1]; break;
			case 177: x[0] = (int32_t)x[0] < (int32_t)x[1]; break;
			case 178: x[0] = x[0] <= x[1]; break;
			case 179: x[0] = (int32_t)x[0] <= (int32_t)x[1]; break;
			default:
				SPVG_REFUSE(c);
				return;
		}
		c->pool[at + k] = x[0];
	}
}

static void read_head(spvg_ctx *c)
{
	unsigned at = 5;
	while (at < c->n && SPVG_OK(c))
	{
		const uint32_t *w = &c->w[at];
		const unsigned op = w[0] & 0xffffu, count = w[0] >> 16;
		unsigned i;
		if (!count || at + count > c->n)
		{
			SPVG_REFUSE(c);
			return;
		}
		c->at_op = op;
		if (op == 54) /* Function */
		{
			if (c->code_begin)
			{
				SPVG_REFUSE(c); /* a second function */
				return;
			}
			c->code_begin = at + count;
		}
		else if (op == 56) /* FunctionEnd */
			c->code_end = at;
		else if (c->code_begin)
		{
			if (op == 248)
			{
				spvg_id *e = id_of(c, w[1]);
				if (c->n_blocks >= SPVG_MAX_BLOCKS)
				{
					SPVG_REFUSE(c);
					return;
				}
				e->kind = SPVG_K_LABEL;
				e->a = c->n_blocks;
				c->blocks[c->n_blocks++].first = at;
			}
			else if (c->n_blocks)
				c->blocks[c->n_blocks - 1].last = at;
		}
		else switch (op)
		{
			case 17:
				/* Capability: Shader, Int16, SampledBuffer, the subgroups' basic
				 * operations, vote, ballot and shuffle, 16-bit and 8-bit storage */
				if (w[1] != 1 && w[1] != 22 && w[1] != 46 && w[1] != 61 && w[1] != 62 && w[1] != 64 && w[1] != 65
						&& w[1] != 4433 && w[1] != 4448)
					SPVG_REFUSE(c);
				break;
			case 11:
				id_of(c, w[1])->kind = SPVG_K_IMPORT;
				c->glsl = w[1];
				break;
			case 15: /* EntryPoint: a vertex, pixel or compute shader */
				if (w[1] != 0 && w[1] != 4 && w[1] != 5)
					SPVG_REFUSE(c);
				c->stage = w[1];
				break;
			case 16:
				if (w[2] == 17 && count >= 6)
				{
					c->local_size[0] = w[3];
					c->local_size[1] = w[4];
					c->local_size[2] = w[5];
				}
				break;
			case 71: /* Decorate */
				if (w[1] < SPVG_MAX_IDS)
				{
					spvg_deco *d = &c->deco[w[1]];
					switch (w[2])
					{
						case 34: d->set = (uint16_t)w[3]; d->flags |= 1; break;
						case 33: d->binding = (uint16_t)w[3]; d->flags |= 2; break;
						case 11:
							d->builtin = (uint16_t)w[3];
							d->flags |= 4;
							if (w[3] == 25)
								c->group_size_id = w[1];
							break;
						case 1: d->spec = (uint16_t)w[3]; d->flags |= 8; break;
						case 6: d->stride = w[3]; break;
						case 3: d->flags |= 16; break;
						case 30: d->location = (uint8_t)w[3]; d->flags |= 64; break;
						case 14: d->flags |= 128; break;
						default: break;
					}
				}
				break;
			case 72: /* MemberDecorate: Offset; the position's place in gl_PerVertex */
				if (w[3] == 11 && w[4] == 0 && w[1] < SPVG_MAX_IDS)
				{
					if (w[2] != 0)
						SPVG_REFUSE(c);
					c->deco[w[1]].flags |= 32;
				}
				if (w[3] == 35)
				{
					if (c->n_offsets >= SPVG_MAX_OFFSETS)
						SPVG_REFUSE(c);
					else
					{
						c->offsets[c->n_offsets].id = w[1];
						c->offsets[c->n_offsets].member = w[2];
						c->offsets[c->n_offsets++].offset = w[4];
					}
				}
				break;
			case 19: define_type(c, w[1], SPVG_T_VOID, 0, 0, 0, 0); break;
			case 20: define_type(c, w[1], SPVG_T_BOOL, SPVG_C_BOOL, 0, 1, 1); break;
			case 21:
				if (w[2] != 32 && w[2] != 16 && w[2] != 8)
					SPVG_REFUSE(c);
				define_type(c, w[1], SPVG_T_INT, (w[2] == 32 ? SPVG_C_SINT : w[2] == 16 ? SPVG_C_S16 : SPVG_C_S8) + !w[3],
						0, 1, 1);
				break;
			case 22:
				if (w[2] != 32)
					SPVG_REFUSE(c);
				define_type(c, w[1], SPVG_T_FLOAT, SPVG_C_FLOAT, 0, 1, 1);
				break;
			case 23:
				define_type(c, w[1], SPVG_T_VECTOR, type_of(c, w[2])->scalar, w[2], w[3], w[3]);
				break;
			case 25: /* Image: its sampled type, dimension, and whether it is sampled or stored to */
				if (w[4] || w[5] > 1 || w[6] || w[7] > 2) /* depth, multisampled */
					SPVG_REFUSE(c);
				define_type(c, w[1], SPVG_T_IMAGE, type_of(c, w[2])->scalar, w[2], 0, 0);
				id_of(c, w[1])->b = w[3] | w[7] << 8 | w[5] << 16;
				break;
			case 26: define_type(c, w[1], SPVG_T_SAMPLER, 0, 0, 0, 0); break;
			case 27:
				define_type(c, w[1], SPVG_T_SAMPLED_IMAGE, type_of(c, w[2])->scalar, w[2], 0, 0);
				id_of(c, w[1])->b = type_of(c, w[2])->b;
				break;
			case 28:
			{
				const uint32_t length = const_of(c, w[3]);
				define_type(c, w[1], SPVG_T_ARRAY, type_of(c, w[2])->scalar, w[2], length,
						length * type_of(c, w[2])->scalars);
				id_of(c, w[1])->b = w[1] < SPVG_MAX_IDS ? c->deco[w[1]].stride : 0;
				break;
			}
			case 29:
				define_type(c, w[1], SPVG_T_RUNTIME_ARRAY, type_of(c, w[2])->scalar, w[2], 0, 0);
				id_of(c, w[1])->b = w[1] < SPVG_MAX_IDS ? c->deco[w[1]].stride : 0;
				break;
			case 30:
			{
				uint32_t scalars = 0;
				if (c->n_members + count - 2 > SPVG_MAX_MEMBERS)
				{
					SPVG_REFUSE(c);
					break;
				}
				for (i = 2; i < count; i++)
				{
					unsigned k;
					spvg_member *mb = &c->members[c->n_members + i - 2];
					mb->type = w[i];
					mb->offset = 0;
					for (k = 0; k < c->n_offsets; k++)
						if (c->offsets[k].id == w[1] && c->offsets[k].member == i - 2)
							mb->offset = c->offsets[k].offset;
					scalars += type_of(c, w[i])->scalars;
				}
				define_type(c, w[1], SPVG_T_STRUCT, 0, 0, count - 2, scalars);
				id_of(c, w[1])->b = c->n_members;
				c->n_members += count - 2;
				break;
			}
			case 32:
				define_type(c, w[1], SPVG_T_POINTER, 0, w[3], 0, 0);
				id_of(c, w[1])->sc = (uint8_t)w[2];
				break;
			case 33: define_type(c, w[1], SPVG_T_FUNCTION, 0, 0, 0, 0); break;
			case 24: /* Matrix */
				SPVG_REFUSE(c);
				break;
			case 41: case 48: c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], 1) != 0; break;
			case 42: case 49: c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], 0) != 0; break;
			case 43: case 50: /* (one of fewer than 32 bits is as its type extends it) */
				c->pool[define_const(c, w[1], w[2])] = spec_value(c, w[2], w[3]);
				break;
			case 44: case 51:
			{
				uint32_t to = define_const(c, w[1], w[2]);
				for (i = 3; i < count && SPVG_OK(c); i++)
				{
					const spvg_id *e = id_of(c, w[i]);
					const unsigned each = type_of(c, e->type)->scalars;
					if (e->kind != SPVG_K_CONST)
					{
						SPVG_REFUSE(c);
						break;
					}
					memcpy(&c->pool[to], &c->pool[e->a], each * sizeof(uint32_t));
					to += each;
				}
				break;
			}
			case 46: case 1: /* ConstantNull; an undefined value is zero */
			{
				const uint32_t to = define_const(c, w[1], w[2]);
				memset(&c->pool[to], 0, type_of(c, w[1])->scalars * sizeof(uint32_t));
				break;
			}
			case 52: fold_spec_op(c, w, count); break;
			case 59: /* Variable */
			{
				const spvg_id *pt = type_of(c, w[1]);
				spvg_id *e = id_of(c, w[2]);
				spvg_var *v;
				if (c->n_vars >= SPVG_MAX_VARS || count > 4)
				{
					SPVG_REFUSE(c);
					break;
				}
				v = &c->vars[c->n_vars];
				memset(v, 0, sizeof(*v));
				v->id = w[2];
				v->type = pt->a;
				e->kind = SPVG_K_VAR;
				e->type = w[1];
				e->sc = (uint8_t)w[3];
				e->a = c->n_vars++;
				break;
			}
			default:
				break;
		}
		at += count;
	}
	if (!c->code_begin || !c->code_end || !c->n_blocks)
		SPVG_REFUSE(c);
}

static spvg_ptr *ptr_of(spvg_ctx *c, uint32_t id, spvg_ptr *whole)
{
	const spvg_id *e = id_of(c, id);
	if (e->kind == SPVG_K_PTR)
		return &c->ptrs[e->a];
	if (e->kind == SPVG_K_VAR)
	{
		/* the variable itself: all of it */
		memset(whole, 0, sizeof(*whole));
		whole->var = e->a;
		whole->type = c->vars[e->a].type;
		return whole;
	}
	SPVG_REFUSE(c);
	memset(whole, 0, sizeof(*whole));
	return whole;
}

static unsigned block_at(spvg_ctx *c, uint32_t label)
{
	const spvg_id *e = id_of(c, label);
	if (e->kind != SPVG_K_LABEL)
	{
		SPVG_REFUSE(c);
		return 0;
	}
	return e->a;
}

/* its number, of those there is a way to (the first of what it is) */
static unsigned block_of(spvg_ctx *c, uint32_t label)
{
	const unsigned b = block_at(c, label);
	if (!c->blocks[b].there)
		SPVG_REFUSE(c);
	return c->blocks[b].number;
}

/* ---- what there is a way to ----
 *
 * A shader of many variants is one module that branches on its
 * specialization constants: what those leave out is left out here, and the
 * device's own compiler never has it. */

/* How many ways go from block @from to block @to: 0 to what a switch has */
static unsigned ways(spvg_ctx *c, unsigned from, unsigned to)
{
	const uint32_t *w = &c->w[c->blocks[from].last];
	const unsigned op = w[0] & 0xffffu, count = w[0] >> 16;
	const uint32_t *chosen;
	unsigned i, n = 0;
	if (!c->blocks[from].there)
		return 0;
	if (op == 249)
		return block_at(c, w[1]) == to;
	if (op == 250)
	{
		if (id_of(c, w[1])->kind == SPVG_K_CONST)
			return block_at(c, c->pool[id_of(c, w[1])->a] ? w[2] : w[3]) == to;
		return (unsigned)(block_at(c, w[2]) == to) + (block_at(c, w[3]) == to);
	}
	if (op == 251)
	{
		if (id_of(c, w[1])->kind == SPVG_K_CONST)
		{
			chosen = &w[2];
			for (i = 3; i + 1 < count; i += 2)
				if (w[i] == c->pool[id_of(c, w[1])->a])
				{
					chosen = &w[i + 1];
					break;
				}
			return block_at(c, *chosen) == to;
		}
		n = block_at(c, w[2]) == to;
		for (i = 3; i + 1 < count; i += 2)
			n += block_at(c, w[i + 1]) == to;
	}
	return n;
}

static int all_constant(spvg_ctx *c, const uint32_t *w, unsigned from, unsigned to)
{
	for (; from < to; from++)
		if (id_of(c, w[from])->kind != SPVG_K_CONST)
			return 0;
	return 1;
}

/* An instruction whose result is a constant, all of what it takes being
 * one, made that; 1 where it was not before. */
static int fold(spvg_ctx *c, unsigned block, const uint32_t *w)
{
	const unsigned op = w[0] & 0xffffu, count = w[0] >> 16;
	uint32_t as_spec[8];
	unsigned i;
	if (op == 245) /* Phi: one value by every way there is */
	{
		const spvg_id *first = NULL;
		for (i = 3; i + 1 < count; i += 2)
		{
			const spvg_id *e = id_of(c, w[i]);
			if (!ways(c, block_at(c, w[i + 1]), block))
				continue;
			if (e->kind != SPVG_K_CONST || (first && memcmp(&c->pool[first->a], &c->pool[e->a],
					type_of(c, w[1])->scalars * sizeof(uint32_t))))
				return 0;
			first = e;
		}
		if (!first || !SPVG_OK(c) || id_of(c, w[2])->kind != SPVG_K_NONE)
			return 0;
		i = first->a;
		memcpy(&c->pool[define_const(c, w[1], w[2])], &c->pool[i], type_of(c, w[1])->scalars * sizeof(uint32_t));
		return 1;
	}
	if (!((op >= 164 && op <= 179) || op == 81 || op == 126 || op == 128 || op == 130 || op == 132 || op == 134 || op == 137
			|| (op >= 194 && op <= 200)) || count > 7 || count < 4 || id_of(c, w[2])->kind != SPVG_K_NONE)
		return 0;
	if (type_of(c, w[1])->scalar == SPVG_C_FLOAT || type_of(c, w[1])->scalar > SPVG_C_BOOL)
		return 0;
	if (op == 166 || op == 167) /* LogicalOr, LogicalAnd: one may be enough */
		for (i = 3; i < 5; i++)
			if (id_of(c, w[i])->kind == SPVG_K_CONST && type_of(c, w[1])->scalars == 1
					&& (c->pool[id_of(c, w[i])->a] != 0) == (op == 166))
			{
				c->pool[define_const(c, w[1], w[2])] = op == 166;
				return 1;
			}
	if (!all_constant(c, w, 3, op == 81 ? 4 : count) || type_of(c, id_of(c, w[3])->type)->scalar > SPVG_C_BOOL
			|| type_of(c, id_of(c, w[3])->type)->scalar == SPVG_C_FLOAT)
		return 0;
	if ((op == 134 || op == 137) && !c->pool[id_of(c, w[4])->a])
		return 0;
	as_spec[0] = w[0] + 0x10000u;
	as_spec[1] = w[1];
	as_spec[2] = w[2];
	as_spec[3] = op;
	for (i = 3; i < count; i++)
		as_spec[i + 1] = w[i];
	fold_spec_op(c, as_spec, count + 1);
	return 1;
}

static void find_blocks(spvg_ctx *c)
{
	unsigned b, at;
	int more;
	do
	{
		/* from the top with the constants there are so far, until no block
		 * is added; then what of their instructions is one too */
		for (b = 0; b < c->n_blocks; b++)
		{
			c->blocks[b].there = !b;
			c->blocks[b].added = 0;
		}
		do
		{
			more = 0;
			for (b = 0; b < c->n_blocks && SPVG_OK(c); b++)
			{
				const uint32_t *w = &c->w[c->blocks[b].last];
				const unsigned op = w[0] & 0xffffu, count = w[0] >> 16;
				unsigned i, first = op == 249 ? 1 : 2, step = op == 251 ? 2 : 1;
				if (!c->blocks[b].there || (op != 249 && op != 250 && op != 251))
					continue;
				for (i = first; i < count; i = op == 251 && i == 2 ? 4 : i + step)
				{
					const unsigned to = block_at(c, w[i]);
					if ((op == 250 && i > 3) || c->blocks[to].there || !ways(c, b, to))
						continue;
					c->blocks[to].there = 1;
					more = 1;
				}
			}
		} while (more);
		for (b = 0; b < c->n_blocks; b++)
			if (c->blocks[b].there)
				for (at = c->blocks[b].first; at < c->blocks[b].last && SPVG_OK(c); at += c->w[at] >> 16)
					more |= fold(c, b, &c->w[at]);
	} while (more && SPVG_OK(c));
}

/* The blocks' numbers, once it is known how many each is */
static void number_blocks(spvg_ctx *c)
{
	unsigned b, number = 0;
	for (b = 0; b < c->n_blocks; b++)
		if (c->blocks[b].there)
		{
			c->blocks[b].number = number;
			number += 1 + c->blocks[b].added;
		}
}

#endif
