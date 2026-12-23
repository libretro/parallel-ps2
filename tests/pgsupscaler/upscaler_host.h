/* A frontend's temporal upscaler as a test host has one (tests/
 * vknegotiate on Vulkan, tests/pgsd3d12 on D3D12): it takes frames of a
 * width it is told to want, and says what each brought - the motion,
 * depth and translucency images' hashes, their texels at the points
 * asked for, the jitter - in the same words on both. */

#ifndef PGS_UPSCALER_HOST_H
#define PGS_UPSCALER_HOST_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>

static struct retro_hw_upscaler_inputs uh_inputs;
static int uh_have, uh_loading = 1;
static unsigned uh_width, uh_frames;
static const char *uh_points;
/* The image's texels, @bytes each, its rows without a gap; the host's,
 * until the next call */
static const uint8_t *uh_read(const struct retro_hw_upscaler_image *image, unsigned bytes);

static bool uh_get_request(void *handle, struct retro_hw_upscaler_request *request)
{
	/* (UH_FROM: off until it has been asked this often) */
	static int asked;
	const int from = getenv("UH_FROM") ? atoi(getenv("UH_FROM")) : 0;
	(void)handle;
	if (asked++ < from)
		return false;
	memset(request, 0, sizeof(*request));
	request->output_width = uh_width * 2;
	request->output_height = uh_width * 7 / 5;
	request->render_width = uh_width;
	request->render_height = uh_width * 7 / 10;
	request->min_render_width = uh_width / 2 + 1;
	request->min_render_height = 1;
	request->max_render_width = uh_width * 2;
	request->max_render_height = 8192;
	/* (UH_MIP_BIAS: another) */
	request->mip_bias = getenv("UH_MIP_BIAS") ? (float)atof(getenv("UH_MIP_BIAS")) : -2.0f;
	return true;
}

static void uh_set_inputs(void *handle, const struct retro_hw_upscaler_inputs *inputs)
{
	(void)handle;
	uh_have = inputs != NULL;
	if (inputs)
		uh_inputs = *inputs;
}

static struct retro_hw_render_upscaler_interface uh_interface = {
	RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION, NULL, uh_get_request, uh_set_inputs
};

/* RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE: none while the
 * content loads, as libretro.h says; @width 0: none at all */
static bool uh_get_interface(void *data, const char *width, const char *points)
{
	if (!width)
		return false;
	uh_width = (unsigned)atoi(width);
	uh_points = points;
	if (uh_loading)
		return false;
	*(const struct retro_hw_render_upscaler_interface **)data = &uh_interface;
	return true;
}

static float uh_half(uint16_t h)
{
	const int e = (h >> 10) & 31, m = h & 1023;
	float f = e ? (float)(m + 1024) : (float)m;
	int s = (e ? e : 1) - 25;
	for (; s > 0; s--)
		f *= 2.0f;
	for (; s < 0; s++)
		f *= 0.5f;
	return (h & 0x8000) ? -f : f;
}

static unsigned long long uh_hash(const uint8_t *p, size_t n)
{
	unsigned long long h = 14695981039346656037ull;
	while (n--)
		h = (h ^ *p++) * 1099511628211ull;
	return h;
}

/* After the video callback: the frame's inputs told. @colour, its
 * picture's texels of @bytes: "edges" is on how many pixels below the
 * text (moving_mesh's) there is a depth and only the ground's colour, or
 * the other way round. */
static void uh_report(unsigned width, unsigned height, const uint8_t *colour, unsigned bytes)
{
	const struct retro_hw_upscaler_inputs *in = &uh_inputs;
	const uint8_t *p;
	const char *at;
	char text[1024];
	size_t length = 0;
	unsigned x, y;

	if (!uh_width)
		return;
	uh_frames++;
	if (!uh_have)
	{
		printf("  upscaler %u: %ux%u, no inputs\n", uh_frames, width, height);
		return;
	}
	uh_have = 0;
	if (in->motion_vectors.width != width || in->motion_vectors.height != height || in->depth.width != width ||
	    in->depth.height != height || !in->motion_vectors.image || !in->depth.image)
	{
		printf("  upscaler %u: FAIL: inputs not of the frame's size\n", uh_frames);
		return;
	}
	text[0] = '\0';
	p = uh_read(&in->motion_vectors, 4);
	printf("  upscaler %u: %ux%u, motion %016llx", uh_frames, width, height, uh_hash(p, (size_t)width * height * 4));
	for (at = uh_points; at && sscanf(at, "%u,%u", &x, &y) == 2; at = strchr(at, ';') ? strchr(at, ';') + 1 : NULL)
		if (x < width && y < height && length < sizeof(text) - 64)
		{
			uint16_t h[2];
			memcpy(h, p + ((size_t)y * width + x) * 4, 4);
			length += (size_t)sprintf(text + length, " (%u,%u: %.3f %.3f)", x, y, (double)uh_half(h[0]), (double)uh_half(h[1]));
		}
	p = uh_read(&in->depth, 4);
	printf(", depth %016llx", uh_hash(p, (size_t)width * height * 4));
	if (colour)
	{
		const uint8_t *ground = colour + (size_t)width * (height - 1) * bytes;
		size_t i, edges = 0;
		for (i = (size_t)width * (height / 8); i < (size_t)width * height; i++)
		{
			float depth;
			memcpy(&depth, p + i * 4, 4);
			edges += (depth > 0.0f) != (memcmp(colour + i * bytes, ground, 3) != 0);
		}
		printf(", edges %lu", (unsigned long)edges);
	}
	if (in->transparency_mask.image)
	{
		size_t i, n = (size_t)width * height, set = 0;
		p = uh_read(&in->transparency_mask, 1);
		for (i = 0; i < n; i++)
			set += p[i] != 0;
		printf(", mask %016llx of %lu", uh_hash(p, n), (unsigned long)set);
	}
	printf(", jitter %.4f %.4f, flags %u%s\n", (double)in->jitter_x, (double)in->jitter_y, in->flags, text);
}

#endif
