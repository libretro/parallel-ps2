/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's list of the pipelines in use (PGSPipelineList.c, was
 * GSRendererPGS's): read, merged and written. MSVC C89.
 *
 * The file: magic, version, then for compute and for graphics the record
 * size and count, the CRC32 of what follows, a word of padding, the
 * compute records and the graphics ones. The 32-byte header keeps the
 * records at their alignment in the buffer read, so they are lent from
 * it, not copied out. Another version is not read. */

#ifndef PGS_PIPELINE_LIST_H_
#define PGS_PIPELINE_LIST_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PGS_LIST_MAGIC   0x4c534750u /* "PGSL" */
#define PGS_LIST_VERSION 7u
#define PGS_LIST_HEADER  32u

/* The records of list file @data (@size bytes, from malloc, so aligned
 * for them), or none: header, size and CRC all have to agree, the record
 * sizes be @rec_compute and @rec_graphics, and the counts at most
 * @max_compute and @max_graphics. Returns 1 with @compute and @graphics
 * pointing into @data (NULL for none), lent for as long as it lives. */
int pgs_pipeline_list_parse(const uint8_t *data, int64_t size, uint32_t rec_compute, uint32_t rec_graphics,
	uint32_t max_compute, uint32_t max_graphics, const uint8_t **compute, unsigned *num_compute,
	const uint8_t **graphics, unsigned *num_graphics);

/* @num_new records @added, then @num_old records @old, each @rec bytes
 * with its 64-bit hash at byte 8, into @out: each hash once, its first
 * record kept, at most @max. Returns how many. */
unsigned pgs_pipeline_list_merge(uint8_t *out, const uint8_t *added, unsigned num_new, const uint8_t *old,
	unsigned num_old, uint32_t rec, unsigned max);

/* The header of a list whose @num_compute and @num_graphics records
 * already follow it in @out. Returns the file's size. */
size_t pgs_pipeline_list_finish(uint8_t *out, uint32_t rec_compute, unsigned num_compute, uint32_t rec_graphics,
	unsigned num_graphics);

#ifdef __cplusplus
}
#endif

#endif
