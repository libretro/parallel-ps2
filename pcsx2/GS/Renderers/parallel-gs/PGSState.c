/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's registers and GIF paths in a savestate (PGSState.h). */

#include <string.h>

#include "PGSState.h"

/* The order the registers go in: an offset into RegisterState and how
 * many of its bytes (UV and FOG: their first word, words[0]). NONE
 * writes zeros, ONES ones; with the top bit set an offset is written,
 * not read. */
#define NONE 0xffff
#define ONES 0xfffe
#define C0 PGS_STATE_CTX0
#define C1 PGS_STATE_CTX1

typedef struct pgs_state_field
{
	uint16_t offset;
	uint16_t size;
} pgs_state_field;

static const pgs_state_field pgs_state_layout[] = {
	{ PGS_STATE_PRIM, 8 }, { PGS_STATE_PRMODECONT, 8 }, { PGS_STATE_TEXCLUT, 8 },
	{ PGS_STATE_SCANMSK, 8 }, { PGS_STATE_TEXA, 8 }, { PGS_STATE_FOGCOL, 8 },
	{ PGS_STATE_DIMX, 8 }, { PGS_STATE_DTHE, 8 }, { PGS_STATE_COLCLAMP, 8 },
	{ PGS_STATE_PABE, 8 }, { PGS_STATE_BITBLTBUF, 8 }, { PGS_STATE_TRXDIR, 8 },
	{ PGS_STATE_TRXPOS, 8 }, { PGS_STATE_TRXREG, 8 },
	/* (an obsolete copy of TRXREG: written, not read) */
	{ PGS_STATE_TRXREG | 0x8000, 8 },
	/* each context: XYOFFSET, TEX0, TEX1, CLAMP, MIPTBP1, MIPTBP2,
	 * SCISSOR, ALPHA, TEST, FBA, FRAME, ZBUF */
	{ C0 + 24, 8 }, { C0 + 0, 8 }, { C0 + 8, 8 }, { C0 + 16, 8 }, { C0 + 32, 8 },
	{ C0 + 40, 8 }, { C0 + 48, 8 }, { C0 + 56, 8 }, { C0 + 64, 8 }, { C0 + 72, 8 },
	{ C0 + 80, 8 }, { C0 + 88, 8 },
	{ C1 + 24, 8 }, { C1 + 0, 8 }, { C1 + 8, 8 }, { C1 + 16, 8 }, { C1 + 32, 8 },
	{ C1 + 40, 8 }, { C1 + 48, 8 }, { C1 + 56, 8 }, { C1 + 64, 8 }, { C1 + 72, 8 },
	{ C1 + 80, 8 }, { C1 + 88, 8 },
	{ PGS_STATE_RGBAQ, 8 }, { PGS_STATE_ST, 8 },
	{ PGS_STATE_UV, 4 }, { PGS_STATE_FOG, 4 },
	/* XYZ, the GIF register (two words of ones), the transfer's X and Y */
	{ NONE, 8 }, { ONES, 8 }, { NONE, 8 }
};

#define PGS_STATE_FIELDS (sizeof(pgs_state_layout) / sizeof(pgs_state_layout[0]))

void pgs_state_write_regs(uint8_t *dst, const void *regs)
{
	const uint8_t *r = (const uint8_t *)regs;
	size_t i;
	for (i = 0; i < PGS_STATE_FIELDS; i++)
	{
		const pgs_state_field *f = &pgs_state_layout[i];
		if (f->offset >= ONES)
			memset(dst, f->offset == ONES ? 0xff : 0, f->size);
		else
			memcpy(dst, r + (f->offset & 0x7fff), f->size);
		dst += f->size;
	}
}

void pgs_state_read_regs(const uint8_t *src, void *regs)
{
	uint8_t *r = (uint8_t *)regs;
	size_t i;
	for (i = 0; i < PGS_STATE_FIELDS; i++)
	{
		const pgs_state_field *f = &pgs_state_layout[i];
		if (!(f->offset & 0x8000))
			memcpy(r + f->offset, src, f->size);
		src += f->size;
	}
}

/* GIFPath: the tag's 16 bytes (NLOOP the low 15 bits of its first
 * word), then the register and the loop */
void pgs_state_write_gif(uint8_t *dst, const void *path)
{
	const uint8_t *p = (const uint8_t *)path;
	uint32_t word, loop;
	memcpy(dst, p, 20);
	memcpy(&word, p, 4);
	memcpy(&loop, p + 20, 4);
	word = (word & ~(uint32_t)0x7fff) | ((word - loop) & 0x7fff);
	memcpy(dst, &word, 4);
}

void pgs_state_read_gif(const uint8_t *src, void *path)
{
	uint8_t *p = (uint8_t *)path;
	memcpy(p, src, 20);
	memset(p + 20, 0, 4);
}

/* (a GIFPath, 24 bytes: GSRendererPGS.cpp checks it) */
#define PGS_STATE_GIF_PATH_SIZE 24

size_t pgs_state_write(uint8_t *dst, uint32_t version, uint32_t header_bytes, uint32_t vram_bytes,
	const void *regs, const void *vram, const void *paths, float internal_q)
{
	uint8_t *ptr = dst;
	unsigned i;

	memcpy(ptr, &version, 4);
	if (header_bytes >= 8)
		memcpy(ptr + 4, &vram_bytes, 4);
	ptr += header_bytes;
	pgs_state_write_regs(ptr, regs);
	ptr += PGS_STATE_REGS_BYTES;
	memcpy(ptr, vram, vram_bytes);
	ptr += vram_bytes;
	for (i = 0; i < 4; i++)
	{
		pgs_state_write_gif(ptr, (const uint8_t *)paths + i * PGS_STATE_GIF_PATH_SIZE);
		ptr += PGS_STATE_GIF_BYTES;
	}
	memcpy(ptr, &internal_q, 4);
	ptr += 4;
	return (size_t)(ptr - dst);
}

void pgs_state_read_tail(const uint8_t *src, void *paths, float *internal_q)
{
	unsigned i;
	for (i = 0; i < 4; i++)
		pgs_state_read_gif(src + i * PGS_STATE_GIF_BYTES, (uint8_t *)paths + i * PGS_STATE_GIF_PATH_SIZE);
	memcpy(internal_q, src + 4 * PGS_STATE_GIF_BYTES, 4);
}
