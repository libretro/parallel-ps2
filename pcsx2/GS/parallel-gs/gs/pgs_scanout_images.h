/* SPDX-License-Identifier: LGPL-3.0+ */

/* The scanout images between paraLLEl-GS and the frontend
 * (pgs_scanout_images.c): the ones the frontend has finished with, kept
 * for the next scanouts of their size, and the ring of the frontend's
 * sync slots, each holding the image it was handed until the slot comes
 * round again. Images are the host's (a Vulkan::Image), each pointer here
 * holding one reference that the host's retain and release count. */

#ifndef PGS_SCANOUT_IMAGES_H_
#define PGS_SCANOUT_IMAGES_H_

#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* An image and its size */
typedef struct pgs_image_ref
{
	void *image;
	uint32_t width, height;
} pgs_image_ref;

typedef struct pgs_image_ops
{
	void (*retain)(void *image);
	void (*release)(void *image);
} pgs_image_ops;

/* The frontend's sync slots, at most (one per bit of its index mask) */
#define PGS_SYNC_SLOTS_MAX 32
/* The spares: one per slot, and the one that comes back as the next is
 * taken */
#define PGS_IMAGE_SPARES_MAX (PGS_SYNC_SLOTS_MAX + 1)

typedef struct pgs_image_spares
{
	pgs_image_ref ref[PGS_IMAGE_SPARES_MAX];
	uint32_t count;
} pgs_image_spares;

/* A spare of @width x @height, its reference the caller's (the first of
 * that size; the last spare takes its place), or NULL for none */
void *pgs_image_spares_take(pgs_image_spares *spares, uint32_t width, uint32_t height);

typedef struct pgs_sync_ring
{
	/* The image each slot was handed, or showed again */
	pgs_image_ref slot[PGS_SYNC_SLOTS_MAX];
	/* The slot the last image was handed over on; UINT32_MAX for none */
	uint32_t last;
	/* What the slots gave up and no other slot holds */
	pgs_image_spares spares;
} pgs_sync_ring;

void pgs_sync_ring_init(pgs_sync_ring *ring);
/* Every image released, the ring as pgs_sync_ring_init leaves it */
void pgs_sync_ring_release(pgs_sync_ring *ring, const pgs_image_ops *ops);
/* The slots the frontend went through since the last handover, up to
 * @index, showed the last image again (a frame it repeated, or a dupe):
 * each holds it until it comes round, giving up what it held. */
void pgs_sync_ring_repeat(pgs_sync_ring *ring, uint32_t slots, uint32_t index, const pgs_image_ops *ops);
/* @image (its reference the ring's now) handed over on slot @index,
 * which gives up what it held: the frontend is done with that */
void pgs_sync_ring_hand_over(pgs_sync_ring *ring, uint32_t slots, uint32_t index, pgs_image_ref image,
	const pgs_image_ops *ops);

/* The last four merged fields the deinterlacer reads, newest first, and
 * the one that left the ring, which the next field is merged into */
typedef struct pgs_field_ring
{
	pgs_image_ref field[4];
	pgs_image_ref spare;
} pgs_field_ring;

/* The spare, its reference the caller's, when it is @width x @height;
 * otherwise it is released and NULL comes back */
void *pgs_field_ring_take_spare(pgs_field_ring *ring, uint32_t width, uint32_t height, const pgs_image_ops *ops);
/* @merged (its reference the ring's now) the newest field. The oldest
 * leaves for the spare unless the ring still holds it under another
 * index; for the first fields the holes are filled from the ones there. */
void pgs_field_ring_push(pgs_field_ring *ring, pgs_image_ref merged, const pgs_image_ops *ops);
/* Every field and the spare released */
void pgs_field_ring_release(pgs_field_ring *ring, const pgs_image_ops *ops);

#ifdef __cplusplus
}
}
#endif

#endif
