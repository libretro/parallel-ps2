/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The texture uploads queued for the next cache upload (pgs_upload_queue.c,
 * was GSRenderer's texture_uploads and its image barriers): each upload
 * as pgs_dispatch_upload_texture takes it, with references held to its
 * image and the buffers it reads, and the layout transitions around
 * them, recorded and let go together. MSVC C89. */

#ifndef PGS_UPLOAD_QUEUE_H_
#define PGS_UPLOAD_QUEUE_H_

#include <stdint.h>
#include "pgs_dispatch.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

typedef struct pgs_upload_queue
{
	pgs_texture_upload_source *uploads;
	VkImageMemoryBarrier2 *pre;  /* UNDEFINED to GENERAL, for the uploads' writes */
	VkImageMemoryBarrier2 *post; /* GENERAL to READ_ONLY_OPTIMAL, for sampling */
	uint32_t count;
	uint32_t capacity;
} pgs_upload_queue;

/* Room for @capacity uploads made up front (more grows it). 0 when it
 * cannot be had. */
int pgs_upload_queue_init(pgs_upload_queue *queue, uint32_t capacity);
/* What is queued let go, and the room. */
void pgs_upload_queue_free(pgs_upload_queue *queue);

/* An upload of @image queued (a reference to it held), its transitions
 * with it: the caller fills in the registers it is made from. NULL when
 * there is no room to be had. */
pgs_texture_upload_source *pgs_upload_queue_push(pgs_upload_queue *queue, struct granite_image_handle *image);
/* The latest upload, NULL for none. */
pgs_texture_upload_source *pgs_upload_queue_back(pgs_upload_queue *queue);

/* @upload's source a CPU scratch copy at @offset of @buffer, its
 * indirection at @offset of @buffer and its dispatch at @indirect_offset
 * of @indirect: references held to each. */
void pgs_upload_set_scratch(pgs_texture_upload_source *upload, struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size);
void pgs_upload_set_indirection(pgs_texture_upload_source *upload, struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size, struct granite_buffer_handle *indirect, VkDeviceSize indirect_offset);

/* The queued uploads recorded (@programs[0] single-sampled, [1] super-
 * sampled): the images made writable, uploaded and made readable; then
 * every reference let go and the queue emptied. */
void pgs_upload_queue_flush(pgs_upload_queue *queue, const pgs_dispatch_ctx *ctx,
	struct granite_program *const *programs);

#ifdef __cplusplus
}
}
#endif

#endif
