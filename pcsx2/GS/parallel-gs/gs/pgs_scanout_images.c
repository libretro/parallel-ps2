/* SPDX-License-Identifier: LGPL-3.0+ */

/* The scanout images between paraLLEl-GS and the frontend
 * (pgs_scanout_images.h). */

#include <string.h>

#include "pgs_scanout_images.h"

void *pgs_image_spares_take(pgs_image_spares *spares, uint32_t width, uint32_t height)
{
	uint32_t i;
	for (i = 0; i < spares->count; i++)
		if (spares->ref[i].width == width && spares->ref[i].height == height)
		{
			void *image = spares->ref[i].image;
			spares->ref[i] = spares->ref[--spares->count];
			return image;
		}
	return NULL;
}

void pgs_sync_ring_init(pgs_sync_ring *ring)
{
	memset(ring, 0, sizeof(*ring));
	ring->last = UINT32_MAX;
}

void pgs_sync_ring_release(pgs_sync_ring *ring, const pgs_image_ops *ops)
{
	uint32_t i;
	for (i = 0; i < PGS_SYNC_SLOTS_MAX; i++)
		if (ring->slot[i].image)
			ops->release(ring->slot[i].image);
	for (i = 0; i < ring->spares.count; i++)
		ops->release(ring->spares.ref[i].image);
	pgs_sync_ring_init(ring);
}

/* An image a slot gave up goes to the spares only when no other slot
 * still holds it. One spare per slot is enough; past that the oldest is
 * only holding a size the mode moved away from. */
static void pgs_sync_ring_give_back(pgs_sync_ring *ring, uint32_t slots, pgs_image_ref image,
	const pgs_image_ops *ops)
{
	pgs_image_spares *spares = &ring->spares;
	uint32_t i;
	if (!image.image)
		return;
	for (i = 0; i < slots; i++)
		if (ring->slot[i].image == image.image)
		{
			ops->release(image.image);
			return;
		}
	if (spares->count > slots)
	{
		ops->release(spares->ref[0].image);
		memmove(&spares->ref[0], &spares->ref[1], --spares->count * sizeof(spares->ref[0]));
	}
	spares->ref[spares->count++] = image;
}

void pgs_sync_ring_repeat(pgs_sync_ring *ring, uint32_t slots, uint32_t index, const pgs_image_ops *ops)
{
	const uint32_t last = ring->last;
	uint32_t i;
	if (last >= slots || !ring->slot[last].image)
		return;
	for (i = (last + 1) % slots; i != index && i != last; i = (i + 1) % slots)
	{
		const pgs_image_ref shown = ring->slot[i];
		ring->slot[i] = ring->slot[last];
		ops->retain(ring->slot[i].image);
		pgs_sync_ring_give_back(ring, slots, shown, ops);
	}
}

void pgs_sync_ring_hand_over(pgs_sync_ring *ring, uint32_t slots, uint32_t index, pgs_image_ref image,
	const pgs_image_ops *ops)
{
	const pgs_image_ref done = ring->slot[index];
	ring->slot[index] = image;
	pgs_sync_ring_give_back(ring, slots, done, ops);
	ring->last = index;
}

void *pgs_field_ring_take_spare(pgs_field_ring *ring, uint32_t width, uint32_t height, const pgs_image_ops *ops)
{
	void *image = ring->spare.image;
	ring->spare.image = NULL;
	if (image && (ring->spare.width != width || ring->spare.height != height))
	{
		ops->release(image);
		image = NULL;
	}
	return image;
}

/* A hole takes another field's image, its own reference */
static void pgs_field_ring_fill(pgs_image_ref *hole, const pgs_image_ref *from, const pgs_image_ops *ops)
{
	if (hole->image)
		return;
	*hole = *from;
	if (hole->image)
		ops->retain(hole->image);
}

void pgs_field_ring_push(pgs_field_ring *ring, pgs_image_ref merged, const pgs_image_ops *ops)
{
	pgs_image_ref *f = ring->field;
	if (ring->spare.image)
		ops->release(ring->spare.image);
	ring->spare.image = NULL;
	if (f[3].image && f[3].image != f[2].image && f[3].image != f[1].image && f[3].image != f[0].image)
		ring->spare = f[3];
	else if (f[3].image)
		ops->release(f[3].image);
	f[3] = f[2];
	f[2] = f[1];
	f[1] = f[0];
	f[0] = merged;

	pgs_field_ring_fill(&f[1], &f[0], ops);
	pgs_field_ring_fill(&f[2], &f[0], ops);
	pgs_field_ring_fill(&f[3], &f[1], ops);
}

void pgs_field_ring_release(pgs_field_ring *ring, const pgs_image_ops *ops)
{
	int i;
	for (i = 0; i < 4; i++)
	{
		if (ring->field[i].image)
			ops->release(ring->field[i].image);
		ring->field[i].image = NULL;
	}
	if (ring->spare.image)
		ops->release(ring->spare.image);
	ring->spare.image = NULL;
}
