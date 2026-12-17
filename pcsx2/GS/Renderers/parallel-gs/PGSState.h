/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's registers and GIF paths in a savestate (PGSState.c):
 * the layout GSRendererPGS::Freeze writes and Defrost reads around local
 * memory. MSVC C89. */

#ifndef PGS_STATE_H_
#define PGS_STATE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where RegisterState (gs_interface.hpp) keeps what a state holds, in
 * bytes; GSRendererPGS.cpp checks these against the struct. Each context
 * is 96 bytes: TEX0, TEX1, CLAMP, XYOFFSET, MIPTBP1, MIPTBP2, SCISSOR,
 * ALPHA, TEST, FBA, FRAME, ZBUF. */
#define PGS_STATE_CTX0       0
#define PGS_STATE_CTX1       96
#define PGS_STATE_PRIM       192
#define PGS_STATE_RGBAQ      200
#define PGS_STATE_ST         208
#define PGS_STATE_UV         216
#define PGS_STATE_FOG        224
#define PGS_STATE_PRMODECONT 232
#define PGS_STATE_TEXCLUT    240
#define PGS_STATE_TEXA       248
#define PGS_STATE_FOGCOL     256
#define PGS_STATE_DIMX       264
#define PGS_STATE_DTHE       272
#define PGS_STATE_COLCLAMP   280
#define PGS_STATE_PABE       288
#define PGS_STATE_BITBLTBUF  296
#define PGS_STATE_TRXPOS     304
#define PGS_STATE_TRXREG     312
#define PGS_STATE_TRXDIR     320
#define PGS_STATE_SCANMSK    328

/* The registers' part of a state, from PRIM to the transfer's (unused)
 * position: what follows the header, before local memory. */
#define PGS_STATE_REGS_BYTES 360
/* A GIF path's: its tag (16 bytes) and register */
#define PGS_STATE_GIF_BYTES 20

/* The registers of @regs (a RegisterState) into @dst, the bytes
 * PGS_STATE_REGS_BYTES; the vertex being built and the GIF register,
 * which the renderer keeps none of, are written as the old states have
 * them. */
void pgs_state_write_regs(uint8_t *dst, const void *regs);
/* @src's registers into @regs; of UV and FOG the first word only
 * (words[0]), as written */
void pgs_state_read_regs(const uint8_t *src, void *regs);

/* GIF path @path (a GIFPath: tag, register, loop) into @dst, its tag's
 * NLOOP counting what was left of the packet */
void pgs_state_write_gif(uint8_t *dst, const void *path);
/* @src's tag and register into @path, the path resuming with none of
 * the packet done (loop 0) */
void pgs_state_read_gif(const uint8_t *src, void *path);

/* A whole state into @dst, the bytes @header_bytes + PGS_STATE_REGS_BYTES
 * + @vram_bytes + 4 * PGS_STATE_GIF_BYTES + 4: the header (@version, then
 * @vram_bytes when @header_bytes has room for it), the registers of @regs,
 * local memory from @vram, the four GIF paths of @paths (GIFPaths, one
 * after another) and internal Q. Returns the bytes written. */
size_t pgs_state_write(uint8_t *dst, uint32_t version, uint32_t header_bytes, uint32_t vram_bytes,
	const void *regs, const void *vram, const void *paths, float internal_q);
/* What follows local memory in a state, at @src: the four GIF paths into
 * @paths (as pgs_state_read_gif) and internal Q */
void pgs_state_read_tail(const uint8_t *src, void *paths, float *internal_q);

#ifdef __cplusplus
}
#endif

#endif
