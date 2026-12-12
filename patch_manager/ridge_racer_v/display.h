/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef LRPS2_RR5_DISPLAY_H
#define LRPS2_RR5_DISPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum lrps2_rr5_display_mode
{
	LRPS2_RR5_DISPLAY_OFF,
	LRPS2_RR5_DISPLAY_AUTO,
	LRPS2_RR5_DISPLAY_MAX
};

enum lrps2_rr5_output
{
	LRPS2_RR5_OUTPUT_VESA,
	LRPS2_RR5_OUTPUT_CABLE
};

/* A requested configuration, not permission to change a renderer's
 * backing. The caller must validate the executable and establish the
 * complete physical address path before activating it. */
typedef struct lrps2_rr5_display
{
	const char *serial;
	uint32_t crc;
	uint32_t flip_entry;
	uint32_t flip_word[2];
	uint32_t half_line;
	uint32_t overlay_entry;
	uint32_t state;
	uint32_t display_env;
	unsigned stock_millihz;
	unsigned mode;
	unsigned output;
	unsigned width;
	unsigned height;
	unsigned pitch;
	unsigned colour_psm;
	unsigned depth_psm;
	unsigned colour_page[2];
	unsigned depth_page;
	unsigned pages_per_buffer;
	unsigned memory_bytes;
} lrps2_rr5_display;

/* Unknown serials, pressings, values and output selections fail closed.
 * AUTO and AUTO (MAX) both require the global no-interlacing hint.
 * OFF clears the result; no pointer to mutable guest memory is retained. */
int lrps2_rr5_display_request(const char *serial, uint32_t crc,
	const char *value, int no_interlacing, const char *output,
	lrps2_rr5_display *result);

/* Check the disc's own display code before installing any hook. These
 * sites do not overlap the existing FPS, graphics or widescreen hooks.
 * This checks original code, not an already patched imported state. */
int lrps2_rr5_display_original(const lrps2_rr5_display *request,
	const void *ee, size_t bytes);

/* Upgrade immutable loop code from older enhanced states while EE is parked.
 * Validate every site before the first write; unchanged runahead writes none. */
int lrps2_rr5_display_resume(const lrps2_rr5_display* request,
	const void* ee, size_t bytes, void (*write_word)(uint32_t, uint32_t));

#ifdef __cplusplus
}
#endif
#endif
