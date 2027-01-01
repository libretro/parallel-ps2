/* SPDX-License-Identifier: LGPL-3.0+ */

#ifndef PGS_FLUSH_PRESSURE_H_
#define PGS_FLUSH_PRESSURE_H_

#include <stdint.h>

/* A submission retires attribute buffers and ends the setup, binning and
 * draw command lists. On the bound-buffer path let dense geometry share
 * those lists when the device can budget a full scratch batch. The pass
 * capacity, hazards and the actual byte limits still flush independently. */
static int pgs_flush_pressure(int use_bda, uint64_t image_budget, uint32_t primitives, uint32_t passes,
	uint64_t images, uint64_t scratch, uint32_t copies, uint32_t palettes)
{
	const uint32_t scratch_limit = 100000000u;
	const uint32_t primitive_limit = !use_bda && image_budget >= scratch_limit ? 65536u : 4096u;
	return primitives >= primitive_limit || passes >= 1024u || images >= image_budget ||
	       scratch >= scratch_limit || copies >= 16384u || palettes >= 4096u;
}

#endif
