/*
 * EE constant shifts and masks as AArch64 bitfield moves
 * (pcsx2/arm64/aR5900ShiftPair.h).
 *
 * Every pair of a constant shift (each kind, each amount) or an ANDI with a
 * low mask, the second reading and writing the first one's destination, is
 * run through the EE's own semantics and, where the recompiler fuses it,
 * through the field it fuses it to: the two agree for every test value.
 * So do SLL, SRL and SRA alone. Pairs on other registers, onto r0, or with
 * an arithmetic shift whose sign bits would reach the mask, are left alone.
 *
 * Built for AArch64 (under qemu elsewhere), the moves are also emitted and
 * run: the encoding agrees with the model, and so does ANDI by any mask.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arm64/aR5900ShiftPair.h"

#if defined(__aarch64__)
#include <sys/mman.h>
#define EESHIFTPAIR_RUN 1
#endif

static int s_bad;

static void check(int ok, const char* what)
{
	printf("  %-62s %s\n", what, ok ? "ok" : "WRONG");
	if (!ok)
		s_bad = 1;
}

static const u64 s_values[] = {
	0, ~(u64)0, (u64)1 << 63, 0x80000000u, 0x7fffffffu, 0xffffffff80000000ull, 0x0123456789abcdefull,
	0xfedcba9876543210ull, 0x00000000ffff8000ull, 0x5555aaaa3333ccccull, 0x8000800080008000ull, 0x00ff00ff7f7f7f7full};
#define EESHIFTPAIR_NVALUES (sizeof(s_values) / sizeof(s_values[0]))

static u64 sext(u64 v, unsigned bits)
{
	const u64 sign = (u64)1 << (bits - 1);
	if (bits >= 64)
		return v;
	v &= (sign << 1) - 1;
	return (v ^ sign) - sign;
}

static u64 low_bits(unsigned width)
{
	return width >= 64 ? ~(u64)0 : ((u64)1 << width) - 1;
}

/* The EE's result for one instruction, low 64 bits */
static u64 ee_run(u32 code, u64 x)
{
	const unsigned sa = (code >> 6) & 31;
	if ((code >> 26) == 0x0c)
		return x & (code & 0xffff);
	switch (code & 0x3f)
	{
		case 0x00: return sext((u64)((u32)x << sa), 32);
		case 0x02: return sext((u64)((u32)x >> sa), 32);
		case 0x03: return sext((u64)((s64)sext(x, 32) >> sa), 32);
		case 0x38: return x << sa;
		case 0x3a: return x >> sa;
		case 0x3b: return (u64)((s64)x >> sa);
		case 0x3c: return x << (sa + 32);
		case 0x3e: return x >> (sa + 32);
		default:   return (u64)((s64)x >> (sa + 32)); /* 0x3f (gcc and clang shift signed values arithmetically) */
	}
}

/* The bitfield move's result */
static u64 field_run(const ee_shiftpair_field* f, u64 x)
{
	u64 v;
	unsigned top;
	if (f->insert)
	{
		v = (x & low_bits(f->width)) << f->lsb;
		top = f->lsb + f->width;
	}
	else
	{
		v = (x >> f->lsb) & low_bits(f->width);
		top = f->width;
	}
	return f->is_signed ? sext(v, top) : v;
}

static u32 shift_op(u32 funct, u32 rt, u32 rd, u32 sa)
{
	return (rt << 16) | (rd << 11) | (sa << 6) | funct;
}

static u32 andi_op(u32 rs, u32 rt, u32 imm)
{
	return (0x0cu << 26) | (rs << 21) | (rt << 16) | imm;
}

static const u32 s_functs[] = {0x00, 0x02, 0x03, 0x38, 0x3a, 0x3b, 0x3c, 0x3e, 0x3f};
#define EESHIFTPAIR_NFUNCTS (sizeof(s_functs) / sizeof(s_functs[0]))
/* Masks: 2^n - 1 for every n, and a few that are not */
#define EESHIFTPAIR_NMASKS 20

static u32 mask_of(unsigned i)
{
	static const u32 other[4] = {0x0000, 0x00fe, 0x0ff0, 0x8000};
	return i < 16 ? (u32)low_bits(i + 1) : other[i - 16];
}

/* Op i of every first or second op, on the given registers */
#define EESHIFTPAIR_NOPS (EESHIFTPAIR_NFUNCTS * 32 + EESHIFTPAIR_NMASKS)
static u32 op_of(unsigned i, u32 src, u32 dst)
{
	if (i < EESHIFTPAIR_NFUNCTS * 32)
		return shift_op(s_functs[i / 32], src, dst, i % 32);
	return andi_op(src, dst, mask_of(i - EESHIFTPAIR_NFUNCTS * 32));
}

#ifdef EESHIFTPAIR_RUN
typedef u64 (*eeshiftpair_fn)(u64);
static a64_emit s_em;
static u8* s_code;

/* Code bytes as a function, without a cast between the two kinds of
 * pointer, once the caches agree on them */
static eeshiftpair_fn as_fn(u8* at)
{
	union { u8* bytes; eeshiftpair_fn fn; } u;
	__builtin___clear_cache((char*)at, (char*)a64_cursor(&s_em));
	u.bytes = at;
	return u.fn;
}

static eeshiftpair_fn emit_field(const ee_shiftpair_field* f)
{
	u8* at = a64_cursor(&s_em);
	ee_shiftpair_emit(&s_em, A64_X(1), A64_X(0), f);
	a64_mov(&s_em, A64_X(0), A64_X(1));
	a64_ret(&s_em);
	return as_fn(at);
}

static eeshiftpair_fn emit_andi(u32 imm)
{
	u8* at = a64_cursor(&s_em);
	a64_and_imm(&s_em, A64_X(1), A64_X(0), (u64)imm);
	a64_mov(&s_em, A64_X(0), A64_X(1));
	a64_ret(&s_em);
	return as_fn(at);
}
#endif

int main(void)
{
	unsigned i, j, v;
	u32 fused = 0, model_wrong = 0, run_wrong = 0, single_wrong = 0, refused_wrong = 0;
	char what[128];
	ee_shiftpair_field f;
	u32 src, dst;
#ifdef EESHIFTPAIR_RUN
	const size_t code_bytes = (size_t)8 << 20;
	s_code = (u8*)mmap(NULL, code_bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (s_code == (u8*)MAP_FAILED)
	{
		printf("mmap failed\n");
		return 1;
	}
	a64_init(&s_em, s_code, code_bytes);
#endif

	printf("== shift pairs ==\n");
	for (i = 0; i < EESHIFTPAIR_NOPS; i++)
		for (j = 0; j < EESHIFTPAIR_NOPS; j++)
		{
			/* r8 -> r9, then r9 -> r9 */
			const u32 first = op_of(i, 8, 9), second = op_of(j, 9, 9);
			if (!ee_shiftpair_match(first, second, &f, &src, &dst))
				continue;
			fused++;
			if (src != 8 || dst != 9 || f.width == 0 || f.lsb + (f.insert ? f.width : 0) > 64 ||
				(!f.insert && f.lsb + f.width > 64))
			{
				model_wrong++;
				continue;
			}
			{
#ifdef EESHIFTPAIR_RUN
				const eeshiftpair_fn fn = emit_field(&f);
#endif
				for (v = 0; v < EESHIFTPAIR_NVALUES; v++)
				{
					const u64 want = ee_run(second, ee_run(first, s_values[v]));
					if (field_run(&f, s_values[v]) != want)
						model_wrong++;
#ifdef EESHIFTPAIR_RUN
					if (fn(s_values[v]) != want)
						run_wrong++;
#endif
				}
			}
		}
	snprintf(what, sizeof(what), "%u pairs fuse", (unsigned)fused);
	check(fused > 9000, what);
	check(model_wrong == 0, "each fused pair is the EE's two instructions");
#ifdef EESHIFTPAIR_RUN
	check(run_wrong == 0, "each emitted bitfield move computes it");
#else
	(void)run_wrong;
#endif

	/* What must not fuse */
	refused_wrong += ee_shiftpair_match(shift_op(0x00, 8, 9, 16), shift_op(0x03, 10, 9, 16), &f, &src, &dst);
	refused_wrong += ee_shiftpair_match(shift_op(0x00, 8, 9, 16), shift_op(0x03, 9, 10, 16), &f, &src, &dst);
	refused_wrong += ee_shiftpair_match(shift_op(0x00, 8, 0, 16), shift_op(0x03, 0, 0, 16), &f, &src, &dst);
	refused_wrong += ee_shiftpair_match(andi_op(8, 0, 0xff), shift_op(0x00, 0, 0, 4), &f, &src, &dst);
	/* SRA 24 then ANDI 0xffff: the mask takes copied sign bits */
	refused_wrong += ee_shiftpair_match(shift_op(0x03, 8, 9, 24), andi_op(9, 9, 0xffff), &f, &src, &dst);
	/* SLL then DSRA: different word sizes */
	refused_wrong += ee_shiftpair_match(shift_op(0x00, 8, 9, 16), shift_op(0x3b, 9, 9, 16), &f, &src, &dst);
	/* DSLL 0 then DSRL 0: a move */
	refused_wrong += ee_shiftpair_match(shift_op(0x38, 8, 9, 0), shift_op(0x3a, 9, 9, 0), &f, &src, &dst);
	/* ANDI by a mask that is not 2^n - 1 */
	refused_wrong += ee_shiftpair_match(andi_op(8, 9, 0x0ff0), shift_op(0x00, 9, 9, 4), &f, &src, &dst);
	check(refused_wrong == 0, "other registers, r0, sign bits, sizes and masks do not fuse");

	printf("== single shifts ==\n");
	for (j = 0; j < 3; j++)
		for (i = 0; i < 32; i++)
		{
			const u32 code = shift_op(s_functs[j], 8, 9, i);
#ifdef EESHIFTPAIR_RUN
			eeshiftpair_fn fn;
#endif
			if (!ee_shiftpair_single(code, &f))
			{
				single_wrong++;
				continue;
			}
#ifdef EESHIFTPAIR_RUN
			fn = emit_field(&f);
#endif
			for (v = 0; v < EESHIFTPAIR_NVALUES; v++)
			{
				if (field_run(&f, s_values[v]) != ee_run(code, s_values[v]))
					single_wrong++;
#ifdef EESHIFTPAIR_RUN
				if (fn(s_values[v]) != ee_run(code, s_values[v]))
					single_wrong++;
#endif
			}
		}
	check(single_wrong == 0, "SLL, SRL and SRA alone: one move each, the EE's result");
	check(!ee_shiftpair_single(shift_op(0x38, 8, 9, 4), &f), "64-bit shifts stay a single shift");

#ifdef EESHIFTPAIR_RUN
	printf("== ANDI ==\n");
	{
		u32 andi_wrong = 0, m;
		for (m = 0; m <= 0xffff; m++)
		{
			const eeshiftpair_fn fn = emit_andi(m);
			for (v = 0; v < EESHIFTPAIR_NVALUES; v++)
				if (fn(s_values[v]) != (s_values[v] & m))
					andi_wrong++;
		}
		check(andi_wrong == 0 && !s_em.error, "ANDI by every mask through the immediate AND");
	}
	munmap(s_code, code_bytes);
#endif

	printf(s_bad ? "FAIL\n" : "PASS\n");
	return s_bad;
}
