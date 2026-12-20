/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's addressing and primitive helpers (pgs_util.c), for C and
 * C++. A register is passed as its 64 bits, as the GS has it. */

#ifndef PGS_UTIL_H_
#define PGS_UTIL_H_

#include <stddef.h>
#include <stdint.h>
#include "shaders/data_structures.h"
#include "pgs_feedback.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The pages a rect of a buffer covers: base_page and a page_width by
 * page_height block of pages page_stride apart, and, for a rect inside
 * one page, which of its blocks (block_mask, all ones otherwise). */
typedef struct pgs_page_rect
{
	uint32_t base_page;
	uint32_t page_width;
	uint32_t page_height;
	uint32_t page_stride;
	uint32_t block_mask;
	uint32_t write_mask;
} pgs_page_rect;

/* A texture axis as sampled: from base, extent texels */
typedef struct pgs_extent1d
{
	uint32_t base;
	uint32_t extent;
} pgs_extent1d;

/* Which of a triangle's three vertices is the provoking corner (x), and
 * which two span the diagonal (y, z). Three plain indices. */
typedef struct pgs_prim_order
{
	int32_t x, y, z;
} pgs_prim_order;

/* The bits of a word a write in psm changes */
uint32_t pgs_psm_word_write_mask(uint32_t psm);

/* The pages and blocks a copy's or upload's rect touches. base_256 is the
 * address / 256 (block aligned); row_length_64 the buffer width. */
pgs_page_rect pgs_compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
	uint32_t row_length_64, uint32_t psm);

/* The pages a texture (TEX0) at block @base_block reads for texels in
 * @uv_bb (x0, y0, x1, y1, inclusive) into @rect; a base that is not page
 * aligned straddles one more page. 0 when that cannot be said (no
 * stride, or a box starting before the texture): all of it is read. */
int pgs_texture_uv_page_rect(uint32_t base_block, uint64_t tex0, const ivec4 *uv_bb, pgs_page_rect *rect);

/* The pages, from a texture's base block @base_block, that a draw which
 * may read the buffer it writes (@feedback, pgs_feedback.c) reads up to
 * the bottom right of its UV box @uv_bb, written to @rect; 0 when
 * @checked (the feedback region was gone through once, the buffer the
 * same) and those pages are all safe to read, nothing to mark. */
int pgs_texture_region_page_rect(uint32_t base_block, const ivec4 *uv_bb, const pgs_potential_feedback *feedback,
	int checked, pgs_page_rect *rect);

/* Where a texture level is: its block and its buffer width */
typedef struct pgs_texture_level
{
	uint32_t base;
	uint32_t stride;
} pgs_texture_level;

/* A texture's levels' page rects, @levels of them: level l covers @rect
 * (x, y, width, height) shifted right by l, where @level[l] is, in
 * @psm's layout */
void pgs_texture_level_page_rects(const uint32_t rect[4], uint32_t levels, const pgs_texture_level *level,
	uint32_t psm, pgs_page_rect *out);

/* Whether a draw with TEST and ZBUF reads or writes depth: a depth test
 * past ALWAYS, or depth written (ZMSK clear) where the alpha test does
 * not imply a mask (NEVER, failing to anything but ZB_ONLY) */
int pgs_state_is_z_sensitive(uint64_t test, uint64_t zbuf);

/* The pages a render pass instance's colour or depth buffer writes: its
 * bounding box @bb (x0, y0, x1, y1, inclusive, not degenerate) over a
 * buffer at @base_page of @fbw pages a row, @page_width_log2 x
 * @page_height_log2 pixel pages. Within one page, its blocks
 * (pgs_compute_page_rect, as @block_psm lays them out); otherwise the
 * whole pages, written as @write_psm's words. */
pgs_page_rect pgs_compute_buffer_page_rect(uint32_t base_page, const ivec4 *bb, uint32_t page_width_log2,
	uint32_t page_height_log2, uint32_t fbw, uint32_t block_psm, uint32_t write_psm);

/* An axis of extent texels as wrap_mode (CLAMP's WMS or WMT) with lo, hi
 * (its MIN, MAX) samples it, over levels mip levels */
pgs_extent1d pgs_compute_effective_texture_extent(uint32_t extent, uint32_t wrap_mode, uint32_t lo, uint32_t hi,
	uint32_t levels);

/* The texels a texture (TEX0, TEX1, CLAMP) samples: its rectangle, the
 * region clamp's or the whole of it, and its levels (TEX1's MXL + 1, no
 * more than the texture's size or the GS's seven allow). TW and TH past
 * 10 are taken as 10. */
typedef struct pgs_texture_rect
{
	uint32_t x, y, width, height;
	uint32_t levels;
} pgs_texture_rect;

pgs_texture_rect pgs_compute_effective_texture_rect(uint64_t tex0, uint64_t tex1, uint64_t clamp);

/* Whether the texture (TEX0, CLAMP) may read the colour (FRAME) or depth
 * (ZBUF) buffer the draw writes. physical_texture_base: the block the
 * texture is at, ~0u for TEX0's TBP0. */
void pgs_compute_has_potential_feedback(uint64_t tex0, uint64_t clamp, uint64_t frame, uint64_t zbuf,
	uint32_t pages_in_vram, int *color_feedback, int *depth_feedback, uint32_t physical_texture_base);

/* Whether a triangle, flat in Q, Z, fog and colour and right angled with
 * its bounding box [lo, hi] as area, can be half of a parallelogram; its
 * corners' order then */
int pgs_triangle_is_parallelogram_candidate(const VertexPosition *pos, const VertexAttribute *attr,
	const int32_t *lo, const int32_t *hi, uint64_t prim, pgs_prim_order *out_order);

/* Whether a candidate (pos, attr in order) and the last one together
 * make the parallelogram, texture coordinates included */
int pgs_triangles_form_parallelogram(const VertexPosition *pos, const VertexAttribute *attr,
	const pgs_prim_order *order, const VertexPosition *last_pos, const VertexAttribute *last_attr,
	const pgs_prim_order *last_order, uint64_t prim);

/* The depth format a render pass binds: a depth buffer given a colour
 * format (or the reverse) takes the depth (colour) format of the same
 * swizzle group as its frame. */
uint32_t pgs_effective_z_psm(uint32_t color_psm, uint32_t depth_psm);

/* Whether a transfer (its BITBLTBUF, TRXPOS, TRXREG, TRXDIR) can be run
 * with a thread writing two 4-bit pixels: a PSMT4 destination with
 * 8-aligned offsets and size, and a 4-bit source when local to local. */
int pgs_copy_is_fused_nibble(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir);

/* The pipeline a transfer runs with: source and destination formats,
 * direction and whether it writes nibbles in pairs, one key. */
uint32_t pgs_copy_pipeline_key(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir);

/* The format a palette for a texture of psm loads as: 0 for a format
 * with no palette, else CT16 for a 16-bit palette format, CT32. */
uint32_t pgs_clut_upload_format(uint32_t psm, uint32_t cpsm);

/* num_tiles rounded up to a multiple of hier_binning (a power of two) */
uint32_t pgs_align_coarse_tiles(uint32_t num_tiles, uint32_t hier_binning);

/* How many coarse tiles a side one binning workgroup takes (1: the flat
 * binner): 2 or 4 for passes of many primitives over a screen wide
 * enough, halved while @subgroup_size invocations per tile would pass
 * the device's @max_invocations a workgroup. */
uint32_t pgs_hierarchical_binning(uint32_t num_primitives, uint32_t coarse_tiles_width, uint32_t coarse_tiles_height,
	uint32_t subgroup_size, uint32_t max_invocations);

/* The hierarchical binner's shared memory, in 1024-primitive units, for
 * @num_primitives (a power of two of them, so few variants; 1 for the
 * flat binner). */
uint32_t pgs_binning_shared_1024(uint32_t hier_binning, uint32_t num_primitives);

/* How many blends the binner may demote (32, or none): only where the
 * pass allows it and every one of its @num_states @states blends. */
uint32_t pgs_binning_blend_demote(int allow, const StateVector *states, uint32_t num_states);

/* Whether a render pass instance may be a field drawn at half height:
 * it ends within the first 256 rows (a game drawing at full height, to
 * halve it after, goes past). */
int pgs_instance_might_field_render(uint32_t base_y, uint32_t coarse_tiles_height, uint32_t coarse_tile_size_log2);

/* A render pass instance's depth use, for pgs_instance_hazard_mask */
#define PGS_INSTANCE_Z_SENSITIVE 1u
#define PGS_INSTANCE_Z_WRITE     2u

/* Which of a render pass's instances (at most 8) touch the same pages,
 * so that they cannot run alongside each other: frame against frame,
 * frame against a depth-reading instance's depth, and depth against
 * depth when both read it and one writes it (z_flags,
 * PGS_INSTANCE_Z_*, one byte each; z_rects read only where depth is
 * read). mask[i] gets a bit for each instance i collides with. Page
 * wrap is not taken into account. Returns whether any do. */
int pgs_instance_hazard_mask(const pgs_page_rect *fb_rects, const pgs_page_rect *z_rects, const uint8_t *z_flags,
	uint32_t num_instances, uint8_t *mask);

/* A texture's TEX0 as its upload sees it: what only shading (TCC, TFX)
 * or the palette's own load (CBP, CSM, CLD) reads cleared, a CT24
 * palette format read as CT32, and for a format with no palette the
 * palette fields cleared too; a 32-bit palette's CSA to its 16 banks.
 * *uses_texa: whether TEXA is part of the texture (a 16-bit palette, or
 * a 24- or 16-bit format with none). Returns the CLUT banks it reads,
 * a bit each (0 with no palette). */
uint32_t pgs_texture_upload_tex0(uint64_t tex0, uint64_t *upload_tex0, int *uses_texa);

/* A HOST_TO_LOCAL transfer's size in whole 64-bit words, the last one
 * holding the end of its last pixel (TRXREG @trxreg, BITBLTBUF
 * @bitbltbuf's DPSM): it is not complete, and not read, before that. */
uint32_t pgs_transfer_upload_qwords(uint64_t trxreg, uint64_t bitbltbuf);

/* A LOCAL_TO_HOST transfer's size in bytes (SPSM's pixels), or 0 if it
 * asks for more than the @vram_size bytes a transfer can address (RRW,
 * RRH and the pixel size come from the guest: a stale or malformed
 * descriptor is read as an empty readback). */
uint32_t pgs_transfer_readback_bytes(uint64_t trxreg, uint64_t bitbltbuf, uint32_t vram_size);

/* Copies into a page a texture is then cached from, over and over (more
 * than this many in a row): the game is doing something questionable,
 * and stalling for CPU uploads keeps its performance fixed. */
#define PGS_COPY_CACHE_HAZARD_LIMIT 400u
#define PGS_COPY_CACHE_HAZARD_SEEN       1u  /* the limit was reached for the first time */
#define PGS_COPY_CACHE_HAZARD_FORCE_WAIT 2u  /* stall for this upload on the CPU */

/* One host upload's step of that count (@current back to back,
 * @max the most seen): @candidate if it is one whole page (only the
 * simple cases, known to fix hazards, are taken to the CPU), and
 * @same_page if it is into the page the last CPU-compatible texture was
 * cached from. Returns PGS_COPY_CACHE_HAZARD_* flags. */
uint32_t pgs_copy_cache_hazard(int candidate, int same_page, uint32_t *current, uint32_t *max);

/* A VRAM copy's descriptor for the copy shaders, written straight into
 * @out (the dispatch's constant data), from its BITBLTBUF, TRXPOS and
 * TRXREG, where its host data starts (in qwords), its place in the
 * flush (@dispatch_order), and its source (@source_bda, @source_size). */
void pgs_transfer_descriptor(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint32_t host_offset_qwords,
	uint32_t dispatch_order, uint64_t source_bda, uint32_t source_size, TransferDescriptor *out);

/* A run of copies one dispatch takes: @range of them from @offset. */
typedef struct pgs_copy_range
{
	uint32_t offset, range;
} pgs_copy_range;

/* The @count copies of pipeline keys @keys (and, where a dispatch binds
 * one source buffer, sources @sources; NULL where it reads any), in
 * dispatch order in @order: sorted by key then source, in the order they
 * came within each (a stable merge sort, @scratch @count long), and the
 * runs that share both in @ranges. Returns the number of runs. */
uint32_t pgs_copy_dispatches(const uint32_t *keys, const uint64_t *sources, uint32_t count, uint32_t *order,
	uint32_t *scratch, pgs_copy_range *ranges);

/* The 8x8-pixel workgroups a VRAM copy of TRXREG @trxreg runs. */
uint32_t pgs_copy_workgroups(uint64_t trxreg);

/* A VRAM copy's work items, { x, y, @copy_index, 0 } for each of its
 * workgroups in rows (TRXREG @trxreg), from workgroup *@cursor on,
 * written straight into @items (the dispatch's constant data) until
 * @capacity are there. Returns how many were written; *@cursor moves on
 * past them (the copy is done when it reaches pgs_copy_workgroups). */
uint32_t pgs_copy_work_items(uint64_t trxreg, uint32_t copy_index, uint32_t *cursor, uint32_t *items,
	uint32_t capacity);

/* The packed GIF loop a tag can run on a specialised handler, an index
 * into a table of them (pgs_gif_packed_handler): none, the common
 * vertex layouts (ST or UV, RGBAQ, then XYZ2 or XYZF2) for each PRIM type,
 * sprites as ST XYZ ST RGBAQ XYZ, line and triangle lists with their
 * vertices unrolled, and A+D only loops of each register count. */
enum
{
	PGS_GIF_HANDLER_NONE = 0,
	PGS_GIF_HANDLER_STQ_XYZ2 = 1,     /* + PRIM type */
	PGS_GIF_HANDLER_STQ_XYZF2 = 9,    /* + PRIM type */
	PGS_GIF_HANDLER_UV_XYZ2 = 17,     /* + PRIM type */
	PGS_GIF_HANDLER_UV_XYZF2 = 25,    /* + PRIM type */
	PGS_GIF_HANDLER_SPRITE_XYZF2 = 33,
	PGS_GIF_HANDLER_SPRITE_XYZ2 = 34,
	PGS_GIF_HANDLER_LINES_XYZ2 = 35,
	PGS_GIF_HANDLER_LINES_XYZF2 = 36,
	PGS_GIF_HANDLER_TRIS_XYZ2 = 37,
	PGS_GIF_HANDLER_TRIS_XYZF2 = 38,
	PGS_GIF_HANDLER_AD_ONLY = 39,     /* + NREG (0: 16 registers) */
	PGS_GIF_HANDLER_COUNT = 55
};

/* The handler (PGS_GIF_HANDLER_*) for a GIF tag's FLG @flg, NLOOP @nloop,
 * NREG @nreg and REGS @regs, drawing PRIM type @prim_type. Only PACKED
 * loops have one. */
uint32_t pgs_gif_packed_handler(uint32_t flg, uint32_t nloop, uint32_t nreg, uint64_t regs, uint32_t prim_type);

/* A texture upload's push constants (the upload shader's registers): its
 * offset, size and source of the level being uploaded, CSA, TEXA's AEM,
 * TA0 and TA1, the palette bank, and REGION_REPEAT's masks and fixes
 * (UINT32_MAX and 0 for an axis that does not repeat by region). */
typedef struct pgs_upload_info
{
	uint32_t off_x, off_y;
	uint32_t width, height;
	uint32_t addr_block;
	uint32_t stride_block;
	uint32_t clut_offset;
	uint32_t aem;
	uint32_t ta0;
	uint32_t ta1;
	uint32_t instance;
	uint32_t umsk, ufix, vmsk, vfix;
} pgs_upload_info;

/* The registers of an upload from (@off_x, @off_y) of TEX0 @tex0, TEXA
 * @texa and CLAMP @clamp, on palette bank @bank. */
void pgs_upload_info_init(uint32_t off_x, uint32_t off_y, uint64_t tex0, uint64_t texa, uint64_t clamp, uint32_t bank,
	pgs_upload_info *info);

/* Mip @level's base block and stride: @base0 and TEX0's TBW for level 0,
 * MIPTBP1's and MIPTBP2's after. */
void pgs_upload_level_source(uint32_t level, uint32_t base0, uint64_t tex0, uint64_t miptbp1, uint64_t miptbp2,
	uint32_t *addr_block, uint32_t *stride_block);

/* The registers moved on to the next mip level: offset and
 * REGION_REPEAT's masks and fixes halved. */
void pgs_upload_info_next_level(pgs_upload_info *info, uint64_t clamp);

/* A texture's TEX1 as its upload sees it: only MXL kept (LCM, MMAG, MMIN,
 * MTBA, L and K only affect shading). */
uint64_t pgs_texture_upload_tex1(uint64_t tex1);

/* A texture of @levels levels (1..7): the MIPTBP1 and MIPTBP2 words its
 * upload sees in @upload (the bases and strides of levels 1.. from
 * @miptbp1 and @miptbp2, those of levels it does not have zero), and
 * levels 1.. base and stride as pairs in @level (level 0's left alone). */
void pgs_texture_upload_levels(uint32_t levels, uint64_t miptbp1, uint64_t miptbp2, uint64_t *upload,
	uint32_t *level);

/* The coarse tile size (log2 pixels) a render pass bins its primitives
 * at: larger as instances x primitives grow, a step smaller when the
 * pass is super-sampled vertically, and larger again until no
 * instance's primitive list passes 48 MiB. bb is the first instance's
 * box (x0, y0, x1, y1), each next one bb_stride bytes on. */
uint32_t pgs_coarse_tile_size_log2(const ivec4 *bb, size_t bb_stride, uint32_t num_instances,
	uint32_t num_primitives, uint32_t sampling_rate_y_log2);

/* Whether a frame buffer of psm written through color_write_mask is a
 * 16-bit channel slice: a 16-bit format, only some of each channel's top
 * five bits written. */
int pgs_write_mask_is_16bit_channel_slice(uint32_t psm, uint32_t color_write_mask);

/* A render pass instance's sampling rates (log2, x and y, in and out),
 * dropped to single samples when textures are not super-sampled with it
 * (textures_super_sampled 0) and it shuffles channels, reads its own
 * depth, or writes depth onto its own frame's page (z_onto_frame). */
void pgs_instance_sampling_rate(int textures_super_sampled, int channel_shuffle, int z_feedback, int z_onto_frame,
	uint32_t *sampling_rate_x_log2, uint32_t *sampling_rate_y_log2);

/* A palette drawn into the frame as two lines of eight pixels from a
 * 32-bit texture, read from that texture instead: where. row is the
 * texture's row, bias its first texel column, width how many columns,
 * and x_offsets the sixteen entries' columns past bias, a byte each,
 * four to a word. */
typedef struct pgs_forwarded_palette
{
	uint32_t row;
	uint32_t bias;
	uint32_t width;
	uint32_t x_offsets[4];
} pgs_forwarded_palette;

/* Whether the last two primitives, lines (pos and attr at the first's
 * three vertices, as recorded: second vertex first), put a palette's
 * sixteen entries on pixels 0 to 7 of rows 0 and 1, every entry a texel
 * of one row of the texture source_tex0/source_clamp describes, unwrapped,
 * within 256 columns, and nothing else within the scissor (lo, hi as
 * x, y). The texels are stepped as the software rasterizer steps them. */
int pgs_forwarded_palette_lines(const VertexPosition *pos, const VertexAttribute *attr, uint64_t source_tex0,
	uint64_t source_clamp, const int32_t *scissor_lo, const int32_t *scissor_hi, pgs_forwarded_palette *out);

/* Whether a draw with these registers can change nothing: a scissor
 * with no area, a depth test that never passes, or colour and depth both
 * left as they are (write masks, an alpha test that never passes and
 * what its failure keeps, a blend that gives the destination back, a Z
 * test left undefined). A GS draw has no other side effect. */
int pgs_draw_is_degenerate(uint64_t prim, uint64_t scissor, uint64_t test, uint64_t frame, uint64_t zbuf,
	uint64_t alpha);

/* What a primitive reading the frame buffer it draws to can be given:
 * none (it cannot read back what it draws), one pixel each (its texels
 * land 1:1 on its pixels), slices, or no hazard tracking at all. */
enum
{
	PGS_FB_FEEDBACK_NONE = 0,
	PGS_FB_FEEDBACK_PIXEL,
	PGS_FB_FEEDBACK_SLICED,
	PGS_FB_FEEDBACK_BYPASS_HAZARDS
};

/* The texels a sprite (quad: two vertices) or triangle reads, as a box
 * of texel coordinates (x0, y0, x1, y1). Conservative, the box takes in
 * linear filtering's neighbours and float rounding; otherwise the last
 * row and column, which raster rules leave unused, are taken off. With
 * a Q of zero or NaN the widest box. uvs, when given, gets the vertices'
 * coordinates in subtexels (two or three pairs); needs_perspective,
 * when given, whether the vertices' Q differ or one is unusable. */
void pgs_compute_uv_bb(const VertexAttribute *attr, uint64_t tex0, uint64_t tex1, uint64_t prim, int quad,
	int conservative, int32_t *uv_bb, int32_t *uvs, int *needs_perspective);

/* A PGS_FB_FEEDBACK_* for a primitive of num_vertices (quad: a sprite)
 * drawn over bb (x0, y0, x1, y1) that reads the buffer it draws to: one
 * pixel each only when its texels land 1:1 within the texture (nearest
 * in [0, 1) subtexels off its pixels, linear on their centres). uv_bb
 * gets its conservative texel box. */
int pgs_deduce_color_feedback_mode(const VertexPosition *pos, const VertexAttribute *attr, uint64_t tex0,
	uint64_t tex1, uint64_t clamp, uint64_t prim, int quad, uint32_t num_vertices, int32_t *uv_bb,
	const int32_t *bb);

/* The lowest run of set bits of @bits (not 0): its first bit in
 * *@first, its length (1 to 32) returned. A page mask walked run by run
 * instead of bit by bit. */
unsigned pgs_bits_lowest_run(uint32_t bits, unsigned *first);

/* Ranges pushed in increasing order, merged where one continues the last.
 * A push that does not continue it hands the merged range back (1) in
 * *@out_offset and *@out_range and starts a new one; flush hands back the
 * last (1), or has none (0). */
typedef struct pgs_range_merger
{
	uint64_t merged_offset;
	uint64_t merged_range;
} pgs_range_merger;

void pgs_range_merger_init(pgs_range_merger *m);
int pgs_range_merger_push(pgs_range_merger *m, uint64_t offset, uint64_t range, uint64_t *out_offset,
	uint64_t *out_range);
int pgs_range_merger_flush(pgs_range_merger *m, uint64_t *out_offset, uint64_t *out_range);

/* The first of @num_words words of @masks with a bit set, or @num_words */
size_t pgs_mask_first_set_word(const uint32_t *masks, size_t num_words);

/* A local transfer's pixels (width by height at x, y of a buffer at
 * base_256 with page_stride, in format psm) copied out of the GS memory
 * into packed rows (readback) or from packed rows into it (upload):
 * 24-bit pixels three bytes, 4-bit two to a byte, the first in the low
 * nibble. 0 for a format with no copy (nothing written). */
int pgs_vram_readback(void *readback_data, const void *host_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t src_x, uint32_t src_y, uint32_t width, uint32_t height, uint32_t vram_mask);
int pgs_vram_upload(void *vram_data, const void *upload_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height, uint32_t vram_mask);

/* A pixel storage format's name, for labels and logs ("?" when unknown). */
const char *pgs_psm_name(uint32_t psm);

#ifdef __cplusplus
}
}
#endif

#endif
