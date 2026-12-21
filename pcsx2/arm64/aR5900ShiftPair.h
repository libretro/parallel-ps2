/* SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team */
/* SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* EE constant shifts and masks as one AArch64 bitfield instruction.
 *
 * A 32-bit EE shift is a shift and a sign extension, two host instructions;
 * as a bitfield move (sbfx, ubfx, sbfiz) it is one. Compilers also extract
 * and insert fields with two instructions in a row on one register, which
 * between them are still a single bitfield move:
 *   SLL then SRL/SRA, DSLL/DSLL32 then DSRL/DSRA/DSRL32/DSRA32
 *     (sign or zero extension of a field: sbfx/ubfx/sbfiz/ubfiz)
 *   SRL/SRA/DSRL/DSRA/DSRL32/DSRA32 then ANDI 2^n-1 (ubfx), the arithmetic
 *     ones only while the field stays clear of the copied sign bits
 *   ANDI 2^n-1 then SLL/DSLL/DSLL32 (ubfiz, or sbfiz once SLL carries the
 *     field into bit 31)
 * The second instruction reads and writes the first one's destination, so
 * the value between them is never seen. (The pairs were first fused by the
 * SW2PS2 port's arm64 recompiler.)
 *
 * Plain arithmetic on instruction words, apart from the one emit call, so
 * tests/eeshiftpair checks every pair against the EE's own semantics. */

#include "common/Pcsx2Types.h"
#include "common/Pcsx2Defs.h"
#include "arm64/a64emit.h"

#ifdef __cplusplus
extern "C" {
#endif

/* dst = the field of src, as one bitfield move:
 *   extract (insert 0): src[lsb + width - 1 : lsb] at bit 0
 *   insert  (insert 1): src[width - 1 : 0] at bit lsb
 * then zero or sign extended above to 64 bits. */
typedef struct ee_shiftpair_field
{
	u8 is_signed;
	u8 insert;
	u8 lsb;
	u8 width;
} ee_shiftpair_field;

enum ee_shiftpair_kind
{
	EE_SHIFTPAIR_NONE,
	EE_SHIFTPAIR_LEFT,
	EE_SHIFTPAIR_RIGHT_LOGICAL,
	EE_SHIFTPAIR_RIGHT_ARITH
};

static PCSX2_INLINE void ee_shiftpair_set(ee_shiftpair_field* f, bool is_signed, bool insert, u32 lsb, u32 width)
{
	f->is_signed = (u8)is_signed;
	f->insert = (u8)insert;
	f->lsb = (u8)lsb;
	f->width = (u8)width;
}

/* A constant shift's kind, its whole amount and its word size */
static PCSX2_INLINE enum ee_shiftpair_kind ee_shiftpair_decode(u32 code, u32* amount, u32* bits)
{
	const u32 sa = (code >> 6) & 31;
	if ((code >> 26) != 0)
		return EE_SHIFTPAIR_NONE;
	*amount = sa;
	*bits = 32;
	switch (code & 0x3f)
	{
		case 0x00: return EE_SHIFTPAIR_LEFT;          /* SLL */
		case 0x02: return EE_SHIFTPAIR_RIGHT_LOGICAL; /* SRL */
		case 0x03: return EE_SHIFTPAIR_RIGHT_ARITH;   /* SRA */
		default: break;
	}
	*bits = 64;
	switch (code & 0x3f)
	{
		case 0x38: return EE_SHIFTPAIR_LEFT;          /* DSLL */
		case 0x3a: return EE_SHIFTPAIR_RIGHT_LOGICAL; /* DSRL */
		case 0x3b: return EE_SHIFTPAIR_RIGHT_ARITH;   /* DSRA */
		default: break;
	}
	*amount = sa + 32;
	switch (code & 0x3f)
	{
		case 0x3c: return EE_SHIFTPAIR_LEFT;          /* DSLL32 */
		case 0x3e: return EE_SHIFTPAIR_RIGHT_LOGICAL; /* DSRL32 */
		case 0x3f: return EE_SHIFTPAIR_RIGHT_ARITH;   /* DSRA32 */
		default: break;
	}
	return EE_SHIFTPAIR_NONE;
}

/* n for ANDI with a mask of 2^n - 1 (n >= 1), else 0 */
static PCSX2_INLINE u32 ee_shiftpair_low_mask(u32 code)
{
	u32 m = code & 0xffff, n = 0;
	if ((code >> 26) != 0x0c || (m & (m + 1)) != 0)
		return 0;
	while (m)
	{
		n++;
		m >>= 1;
	}
	return n;
}

/* SLL, SRL and SRA alone: the shift and its sign extension as one move */
static PCSX2_INLINE bool ee_shiftpair_single(u32 code, ee_shiftpair_field* f)
{
	u32 sa, bits;
	switch (ee_shiftpair_decode(code, &sa, &bits))
	{
		case EE_SHIFTPAIR_LEFT:
			if (bits != 32)
				return false;
			ee_shiftpair_set(f, true, true, sa, 32 - sa);
			return true;
		case EE_SHIFTPAIR_RIGHT_LOGICAL:
			if (bits != 32)
				return false;
			/* (by 0 the word is sign extended as it is) */
			ee_shiftpair_set(f, sa == 0, false, sa, 32 - sa);
			return true;
		case EE_SHIFTPAIR_RIGHT_ARITH:
			if (bits != 32)
				return false;
			ee_shiftpair_set(f, true, false, sa, 32 - sa);
			return true;
		default:
			return false;
	}
}

/* first then second as one move. *src and *dst get the registers it reads
 * and writes; dst is never r0. */
static PCSX2_INLINE bool ee_shiftpair_match(u32 first, u32 second, ee_shiftpair_field* f, u32* src, u32* dst)
{
	const bool first_andi = (first >> 26) == 0x0c;
	const bool second_andi = (second >> 26) == 0x0c;
	const u32 dest = first_andi ? (first >> 16) & 31 : (first >> 11) & 31;
	const u32 second_src = second_andi ? (second >> 21) & 31 : (second >> 16) & 31;
	const u32 second_dest = second_andi ? (second >> 16) & 31 : (second >> 11) & 31;
	u32 a, a_bits, b, b_bits, n;
	enum ee_shiftpair_kind k, k2;
	if (dest == 0 || second_src != dest || second_dest != dest)
		return false;
	*dst = dest;
	*src = first_andi ? (first >> 21) & 31 : (first >> 16) & 31;

	if (first_andi)
	{
		n = ee_shiftpair_low_mask(first);
		if (n == 0 || ee_shiftpair_decode(second, &b, &b_bits) != EE_SHIFTPAIR_LEFT)
			return false;
		if (b_bits == 32 && b + n >= 32)
			ee_shiftpair_set(f, true, true, b, 32 - b);
		else
			ee_shiftpair_set(f, false, true, b, n < b_bits - b ? n : b_bits - b);
		return true;
	}

	k = ee_shiftpair_decode(first, &a, &a_bits);
	if (k == EE_SHIFTPAIR_NONE)
		return false;
	if (k != EE_SHIFTPAIR_LEFT)
	{
		n = ee_shiftpair_low_mask(second);
		if (n == 0 || (k == EE_SHIFTPAIR_RIGHT_ARITH && a + n > a_bits))
			return false;
		ee_shiftpair_set(f, false, false, a, n < a_bits - a ? n : a_bits - a);
		return true;
	}

	k2 = ee_shiftpair_decode(second, &b, &b_bits);
	if ((k2 != EE_SHIFTPAIR_RIGHT_LOGICAL && k2 != EE_SHIFTPAIR_RIGHT_ARITH) || b_bits != a_bits ||
		(a_bits == 64 && a == 0 && b == 0))
		return false;
	{
		/* (a 32-bit right shift by 0 keeps the sign extension) */
		const bool is_signed = k2 == EE_SHIFTPAIR_RIGHT_ARITH || (a_bits == 32 && b == 0);
		if (b >= a)
			ee_shiftpair_set(f, is_signed, false, b - a, a_bits - b);
		else
			ee_shiftpair_set(f, is_signed, true, a - b, a_bits - a);
	}
	return true;
}

static PCSX2_INLINE void ee_shiftpair_emit(a64_emit* m, a64r d, a64r s, const ee_shiftpair_field* f)
{
	if (f->insert)
	{
		if (f->is_signed)
			a64_sbfiz(m, d, s, f->lsb, f->width);
		else
			a64_ubfiz(m, d, s, f->lsb, f->width);
	}
	else if (f->is_signed)
		a64_sbfx(m, d, s, f->lsb, f->width);
	else
		a64_ubfx(m, d, s, f->lsb, f->width);
}

#ifdef __cplusplus
}
#endif
