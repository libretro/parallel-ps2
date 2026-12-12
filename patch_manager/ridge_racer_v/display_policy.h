/* SPDX-License-Identifier: GPL-3.0+ */
/* Included once by patch_manager.c. Region-specific sites were checked
 * against each disc's executable, not inferred from another region. */
#include "display.h"

typedef struct rr5_display_disc
{
	const char *serial;
	uint32_t crc;
	uint32_t flip_entry;
	uint32_t flip_word[2];
	uint32_t half_line;
	uint32_t overlay_entry;
	uint32_t state;
	unsigned millihz;
} rr5_display_disc;

static const rr5_display_disc rr5_display_discs[] = {
	{"SLPS-20001", 0x4f9c7fcfu, 0x002206c0u,
		{0x3c030034u, 0x24645900u}, 0x00220738u, 0x00247db8u, 0x00345900u, 59940},
	{"SLUS-20002", 0x06ad9ca0u, 0x00220678u,
		{0x3c030034u, 0x24647080u}, 0x002206f0u, 0x00247ba0u, 0x00347080u, 59940},
	{"SCES-50000", 0x5bbc2f40u, 0x002206b8u,
		{0x3c030035u, 0x2464f880u}, 0x00220730u, 0x002486f8u, 0x0034f880u, 50000}};

int lrps2_rr5_display_request(const char *serial, uint32_t crc,
	const char *value, int no_interlacing, const char *output,
	lrps2_rr5_display *result)
{
	const rr5_display_disc *disc;
	size_t i;
	unsigned mode, cable;

	if (!result)
		return 0;
	memset(result, 0, sizeof(*result));
	if (!serial || !value || !output || !no_interlacing)
		return 0;
	if (!strcmp(value, "AUTO"))
		mode = LRPS2_RR5_DISPLAY_AUTO;
	else if (!strcmp(value, "AUTO (MAX)"))
		mode = LRPS2_RR5_DISPLAY_MAX;
	else
		return 0;
	if (!strcmp(output, "Progressive (VESA)"))
		cable = 0;
	else if (!strcmp(output, "Progressive (Cable)"))
		cable = 1;
	else
		return 0;

	disc = NULL;
	for (i = 0; i < COUNT(rr5_display_discs); i++)
		if (rr5_display_discs[i].crc == crc &&
			!strcmp(rr5_display_discs[i].serial, serial))
		{
			disc = &rr5_display_discs[i];
			break;
		}
	if (!disc)
		return 0;
	result->serial = disc->serial;
	result->crc = disc->crc;
	result->flip_entry = disc->flip_entry;
	result->flip_word[0] = disc->flip_word[0];
	result->flip_word[1] = disc->flip_word[1];
	result->half_line = disc->half_line;
	result->overlay_entry = disc->overlay_entry;
	result->state = disc->state;
	result->display_env = disc->state + 0x300u;
	result->stock_millihz = disc->millihz;
	result->mode = mode;
	result->output = cable ? LRPS2_RR5_OUTPUT_CABLE : LRPS2_RR5_OUTPUT_VESA;
	result->width = cable ? 720 : 640;
	result->height = 480;
	result->pitch = cable ? 768 : 640;
	result->colour_psm = 0; /* PSMCT32: retain the game's stored alpha. */
	result->depth_psm = mode == LRPS2_RR5_DISPLAY_MAX ? 0x30 : 0x31;
	result->pages_per_buffer = (result->pitch / 64) * (result->height / 32);
	result->colour_page[0] = 512;
	result->colour_page[1] = 512 + result->pages_per_buffer;
	result->depth_page = 512 + 2 * result->pages_per_buffer;
	result->memory_bytes = 8388608u;
	return (int)mode;
}

static uint32_t rr5_display_word(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int lrps2_rr5_display_original(const lrps2_rr5_display *request,
	const void *ee, size_t bytes)
{
	const unsigned char *p;
	if (!request || !request->mode || !ee ||
		request->flip_entry > bytes || bytes - request->flip_entry < 8 ||
		request->half_line > bytes || bytes - request->half_line < 4 ||
		request->overlay_entry > bytes || bytes - request->overlay_entry < 0x164)
		return 0;
	p = (const unsigned char *)ee;
	return rr5_display_word(p + request->flip_entry) == request->flip_word[0] &&
		   rr5_display_word(p + request->flip_entry + 4) == request->flip_word[1] &&
		   rr5_display_word(p + request->half_line) == 0x10600004u &&
		   rr5_display_word(p + request->overlay_entry) == 0x00023140u &&
		   rr5_display_word(p + request->overlay_entry + 0x38) == 0x3c031d35u &&
		   rr5_display_word(p + request->overlay_entry + 0xb4) == 0x29022800u &&
		   rr5_display_word(p + request->overlay_entry + 0x160) == 0x28620e00u;
}

int lrps2_rr5_display_resume(const lrps2_rr5_display* request,
	const void* ee, size_t bytes, void (*write_word)(uint32_t, uint32_t))
{
	static const unsigned offsets[4] = {0, 0x38, 0xb4, 0x160};
	static const uint32_t original[4] = {0x00023140u, 0x3c031d35u, 0x29022800u, 0x28620e00u};
	uint32_t wanted[4], current[4];
	const unsigned char* p;
	unsigned i;
	if (!request || !ee || !write_word ||
		(request->mode != LRPS2_RR5_DISPLAY_AUTO && request->mode != LRPS2_RR5_DISPLAY_MAX) ||
		(request->width != 640 && request->width != 720) ||
		!request->overlay_entry || request->overlay_entry > bytes ||
		bytes - request->overlay_entry < 0x164)
		return 0;
	p = (const unsigned char*)ee;
	wanted[0] = 0x000231c0u;
	wanted[1] = request->width == 720 ? 0x3c032136u : 0x3c032135u;
	wanted[2] = request->width == 720 ? 0x29022d00u : 0x29022800u;
	wanted[3] = 0x28621e00u;
	for (i = 0; i < 4; i++)
	{
		current[i] = rr5_display_word(p + request->overlay_entry + offsets[i]);
		if (current[i] != original[i] && current[i] != wanted[i])
			return 0;
	}
	for (i = 0; i < 4; i++)
		if (current[i] != wanted[i])
			write_word(request->overlay_entry + offsets[i], wanted[i]);
	return 1;
}
