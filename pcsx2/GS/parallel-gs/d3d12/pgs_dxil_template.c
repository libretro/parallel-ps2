/* paraLLEl-GS on D3D12: see pgs_dxil_template.h. MSVC C89. */
#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>
#include <lrc_hash.h>

#include "pgs_dxil_template.h"
#include "../gs/shaders/pgs_dxil_templates.inc"

/* a table row's columns */
enum { PGS_T_NO16, PGS_T_WAVE, PGS_T_X, PGS_T_Y, PGS_T_MASK, PGS_T_OFFSET, PGS_T_SIZE, PGS_T_BITS };

uint8_t *pgs_dxil_templates_open(void)
{
	size_t wrote = 0;
	uint8_t *templates = (uint8_t *)malloc(PGS_DXIL_TEMPLATES_SIZE);
	if (templates && (rzstd_decode(templates, PGS_DXIL_TEMPLATES_SIZE, pgs_dxil_template_frame,
			sizeof(pgs_dxil_template_frame), &wrote) != RZSTD_PROCESS_END || wrote != PGS_DXIL_TEMPLATES_SIZE))
	{
		free(templates);
		templates = NULL;
	}
	return templates;
}

static void pgs_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* MD5 over the container past its digest, with DXIL's own last blocks: the
 * bit count leads them, and (bit count >> 2) | 1 ends them. */
void pgs_dxil_digest(const uint8_t *module, size_t size, uint8_t digest[16])
{
	const uint8_t *data = module + 20;
	const size_t bytes = size - 20;
	const size_t whole = bytes & ~(size_t)63;
	const unsigned rest = (unsigned)(bytes - whole);
	const uint32_t bits = (uint32_t)bytes * 8u;
	uint8_t block[64];
	MD5_CTX md5;

	MD5_Init(&md5);
	MD5_Update(&md5, data, (unsigned long)whole);
	memset(block, 0, sizeof(block));
	if (rest >= 56)
	{
		memcpy(block, data + whole, rest);
		block[rest] = 0x80;
		MD5_Update(&md5, block, 64);
		memset(block, 0, sizeof(block));
	}
	else
	{
		memcpy(block + 4, data + whole, rest);
		block[4 + rest] = 0x80;
	}
	pgs_put32(block, bits);
	pgs_put32(block + 60, (bits >> 2) | 1u);
	MD5_Update(&md5, block, 64);
	pgs_put32(digest, md5.a);
	pgs_put32(digest + 4, md5.b);
	pgs_put32(digest + 8, md5.c);
	pgs_put32(digest + 12, md5.d);
}

/* @value over the constant at bit @at: a signed VBR of five 8-bit chunks,
 * the first four marked as going on */
static void pgs_dxil_write_constant(uint8_t *module, uint32_t at, uint32_t value)
{
	uint32_t low = value << 1, high = 0;
	unsigned k, bit;
	if (value & 0x80000000u)
	{
		/* negative: the magnitude, and the low bit set */
		const uint32_t magnitude = 0u - value;
		low = (magnitude << 1) | 1u;
		high = magnitude >> 31;
	}
	for (k = 0; k < 5; k++)
	{
		uint32_t chunk = k < 4 ? (low >> (7 * k)) & 0x7fu : ((low >> 28) | (high << 4)) & 0x7fu;
		if (k < 4)
			chunk |= 0x80u;
		for (bit = 0; bit < 8; bit++)
		{
			const uint32_t to = at + 8 * k + bit;
			module[to >> 3] = (uint8_t)((module[to >> 3] & ~(1u << (to & 7))) | (((chunk >> bit) & 1u) << (to & 7)));
		}
	}
}

const uint8_t *pgs_dxil_template_at(const uint8_t *templates, unsigned index, size_t *size)
{
	if (index >= PGS_DXIL_TEMPLATES)
		return NULL;
	*size = pgs_dxil_template_table[index][PGS_T_SIZE];
	return templates + pgs_dxil_template_table[index][PGS_T_OFFSET];
}

uint8_t *pgs_dxil_template_build(const uint8_t *templates, unsigned no16, unsigned wave,
	uint32_t x_log2, uint32_t y_log2, uint32_t vram_mask, const uint32_t values[5], size_t *size)
{
	unsigned i, w;
	uint8_t *module;
	for (i = 0; i < PGS_DXIL_TEMPLATES; i++)
	{
		const uint32_t *t = pgs_dxil_template_table[i];
		if (t[PGS_T_NO16] != no16 || t[PGS_T_WAVE] != wave || t[PGS_T_X] != x_log2 || t[PGS_T_Y] != y_log2 ||
			t[PGS_T_MASK] != vram_mask)
			continue;
		module = (uint8_t *)malloc(t[PGS_T_SIZE]);
		if (!module)
			return NULL;
		memcpy(module, templates + t[PGS_T_OFFSET], t[PGS_T_SIZE]);
		for (w = 0; w < 5; w++)
			pgs_dxil_write_constant(module, t[PGS_T_BITS + w], values[w]);
		pgs_dxil_digest(module, t[PGS_T_SIZE], module + 4);
		*size = t[PGS_T_SIZE];
		return module;
	}
	return NULL;
}
