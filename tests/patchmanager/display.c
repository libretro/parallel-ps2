/* Synthetic configuration and address-space checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ridge_racer_v/display.h"
#include "../../patch_manager/ridge_racer_v/render.h"
#include "../../pcsx2/GS/GSDepthAddress.h"

static int failed;
#define CHECK(x) do { if (!(x)) { printf("display policy: line %u\n", (unsigned)__LINE__); failed++; } } while (0)
static void put32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static unsigned char* resume_ram;
static unsigned resume_count;
static void resume_write(uint32_t address, uint32_t value)
{
	put32(resume_ram + address, value);
	resume_count++;
}

int check_rr5_display(void)
{
	static const char *serials[] = {"SLPS-20001", "SLUS-20002", "SCES-50000"};
	static const uint32_t crcs[] = {0x4f9c7fcfu, 0x06ad9ca0u, 0x5bbc2f40u};
	static const char *modes[] = {"AUTO", "AUTO (MAX)"};
	static const char *outputs[] = {"Progressive (VESA)", "Progressive (Cable)"};
	static const unsigned high_formats[] = {0x1b, 0x24, 0x2c};
	lrps2_rr5_display d, empty;
	size_t boot_count;
	unsigned char used[1024];
	unsigned char *ram;
	unsigned g, m, o, i, b, p;
	unsigned sprite_lo, sprite_hi;
	uint64_t raw[12], view[12], texture, dispfb;
	rr5_render_cache *cache;
	uint64_t cached[2][12];
	float s, t;
	uint16_t u, v;

	memset(&empty, 0, sizeof(empty));
	CHECK(lrps2_rr5_display_boot(NULL, NULL) == NULL);
	boot_count = 1;
	CHECK(lrps2_rr5_display_boot(NULL, &boot_count) == NULL && boot_count == 0);
	CHECK(lrps2_rr5_display_request(serials[0], crcs[0], "AUTO", 1, "Progressive (VESA)", &d));
	CHECK(lrps2_rr5_display_boot(&d, &boot_count) != NULL && boot_count != 0);
	d.serial = NULL;
	CHECK(lrps2_rr5_display_boot(&d, &boot_count) == NULL && boot_count == 0);
	d.serial = serials[0]; d.mode = 99;
	CHECK(lrps2_rr5_display_boot(&d, &boot_count) == NULL && boot_count == 0);
	d.mode = LRPS2_RR5_DISPLAY_AUTO; d.output = 99;
	CHECK(lrps2_rr5_display_boot(&d, &boot_count) == NULL && boot_count == 0);
	/* Captured menu atlas sprite: 64 screen pixels cover 65 atlas
	 * texels, with native coverage ending before the neighboring row. */
	CHECK(rr5_render_sprite_axis(8432, 9456, 3072, 4112, 256, 0, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 192 && sprite_hi == 255);
	/* Captured HUD dial, with a half-line lower endpoint beyond the
	 * native scissor. Neither the neighboring atlas row nor the clipped
	 * endpoint was sampled by the stock raster. */
	CHECK(rr5_render_sprite_axis_clipped(10256, 7056, 3216, 0, 256, 0, 0, 639, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 0 && sprite_hi == 198);
	CHECK(rr5_render_sprite_axis_clipped(3592, 1992, 3216, 0, 256, 0, 0, 223, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 1 && sprite_hi == 197);
	CHECK(rr5_render_sprite_clamp(5, 0, 198, 1, 197) ==
		(10u | ((uint64_t)198 << 14) | ((uint64_t)197 << 34)));
	CHECK(rr5_render_sprite_clamp(0, 192, 255, 1, 197) ==
		(10u | ((uint64_t)192 << 4) | ((uint64_t)255 << 14) |
		((uint64_t)1 << 24) | ((uint64_t)197 << 34)));
	CHECK(!rr5_render_sprite_axis_clipped(0, 16, 0, 16, 256, 0, 1, 0, &sprite_lo, &sprite_hi));
	CHECK(!rr5_render_sprite_axis_clipped(0, 16, 0, 16, 256, 0, 1, 2, &sprite_lo, &sprite_hi));
	CHECK(rr5_render_sprite_axis(1528, 1016, 2320, 1280, 256, 1, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 80 && sprite_hi == 144);
	CHECK(!rr5_render_sprite_axis(0, 0, 0, 16, 256, 0, &sprite_lo, &sprite_hi));
	CHECK(rr5_render_sprite_axis(-1, 16, 0, 16, 256, 0, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 0 && sprite_hi == 0);
	/* The information panel starts one pixel off the left edge. Bound
	 * only samples visible through the original scissor, including a
	 * reversed sprite and a sprite wholly outside the visible raster. */
	CHECK(rr5_render_sprite_axis_clipped(10224, -16, 10256, 0, 1024, 0,
		0, 639, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 1 && sprite_hi == 639);
	CHECK(rr5_render_sprite_axis_clipped(3584, 2712, 1760, 0, 128, 0,
		0, 223, &sprite_lo, &sprite_hi));
	CHECK(sprite_lo == 1 && sprite_hi == 107);
	CHECK(!rr5_render_sprite_axis_clipped(-32, -16, 0, 16, 256, 0,
		0, 639, &sprite_lo, &sprite_hi));
	CHECK(!rr5_render_sprite_axis(0, 32, 4096, 4128, 256, 0, &sprite_lo, &sprite_hi));
	CHECK(rr5_render_depth(0x00ffffffu, 0) == 0x0fffffffu);
	CHECK(rr5_render_depth(0x81234567u, 1) == 0x01234567u);
	texture = ((uint64_t)0x13 << 20) | ((uint64_t)20 << 14) | 2241;
	CHECK(rr5_render_colour_lookup(texture, 15, &p) && p == 70);
	CHECK(!rr5_render_colour_lookup(texture, 5, &p));
	CHECK(!rr5_render_colour_lookup(texture, 15, NULL));
	for (i = 0; i < 3; i++)
	{
		texture = 6720 + i * 32 + ((uint64_t)10 << 14) + ((uint64_t)10 << 26) + ((uint64_t)8 << 30);
		CHECK(rr5_render_channel_tile(texture, 5, 0x8000000068ull, 0xff000000000a0000ull));
		CHECK(!rr5_render_channel_tile(texture, 5, 0x8000000044ull, 0xff000000000a0000ull));
		memset(raw, 0, sizeof(raw));
		raw[0] = texture; raw[2] = 5; raw[7] = 0x8000000068ull;
		raw[10] = 0xff000000000a0000ull;
		rr5_render_context(view, raw, 640, 1);
		CHECK(((view[0] >> 26) & 15u) == 6 && ((view[0] >> 30) & 15u) == 5);
	}
	memset(raw, 0, sizeof(raw));
	raw[10] = ((uint64_t)10 << 16) | 210;
	raw[11] = ((uint64_t)1 << 24) | 140;
	rr5_render_context(view, raw, 720, 2);
	CHECK(view[10] == raw[10]); /* auxiliary scene keeps native raster */
	CHECK(view[11] == raw[11]); /* native Z24 view, including atlas high byte */
	CHECK(rr5_render_cache_create(640, 0) == NULL);
	CHECK(rr5_render_cache_create(641, 1) == NULL);
	cache = rr5_render_cache_create(720, 1);
	CHECK(cache != NULL);
	if (cache)
	{
		memset(raw, 0, sizeof(raw));
		raw[10] = (uint64_t)10 << 16;
		cache->view[0] = cached[0];
		cache->view[1] = cached[1];
		CHECK(rr5_render_cache_view(cache, raw, 2) == raw);
		CHECK(rr5_render_cache_view(cache, raw, 0) == cached[0]);
		CHECK(((unsigned)cached[0][10] & 1023u) == 512);
		CHECK(cache->valid == 1);
		CHECK(rr5_render_cache_view(cache, raw, 1) == cached[1]);
		CHECK(cache->valid == 3);
		raw[10] |= 70;
		CHECK(rr5_render_cache_view(cache, raw, 0) == cached[0]);
		CHECK(((unsigned)cached[0][10] & 1023u) == 692);
		CHECK(((unsigned)cached[1][10] & 1023u) == 512);
		rr5_render_cache_destroy(cache);
	}
	s = 0.5f; t = 0.4375f; u = 640 * 16; v = 224 * 16;
	texture = ((uint64_t)10 << 14) | ((uint64_t)8 << 30);
	rr5_render_attribute(&s, &t, &u, &v, texture, 720);
	CHECK(s == 0.5625f && t > 0.46874f && t < 0.46876f);
	CHECK(u == 720 * 16 && v == 480 * 16);
	CHECK(rr5_render_depth(0x1234567fu, 1) == 0x0234567fu);
	CHECK(rr5_render_depth(0x00234567u, 0) == 0x02345670u);
	CHECK(rr5_render_depth(0x02345671u, 1) > rr5_render_depth(0x00234567u, 0));
	CHECK(rr5_render_depth(0xffffffffu, 1) == 0x0fffffffu);

	/* Preserve the native filter for complete auxiliary feedback copies. */
	for (b = 0; b < 2; b++)
	{
		uint64_t aux = b ? 0x0000000a6802abc0ull : 0x0000000a6802a300ull;
		uint64_t cl = 5, tf = 0x60;
		uint32_t dirty = 0;
		CHECK(rr5_render_aux_min_filter(aux, 0x40, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(rr5_render_aux_min_filter(aux, 0x40, 0xa0046, 0x356, 0, 0, 10240, 3584, 0, 0, 10240, 3584));
		CHECK(!rr5_render_aux_min_filter(aux, 0x60, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x44, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x00, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux ^ 32u, 0x40, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux ^ ((uint64_t)1 << 20), 0x40, 0xa0000, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x40, 0xa015e, 0x356, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x40, 0xa0000, 0x256, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x40, 0xa0000, 0x346, 10240, 3584, 0, 0, 10240, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x40, 0xa0000, 0x356, 10240, 3584, 0, 0, 5120, 3584, 0, 0));
		CHECK(!rr5_render_aux_min_filter(aux, 0x40, 0xa0000, 0x356, 10240, 3584, 0, 0, 0, 3584, 10240, 0));
		rr5_render_restore_texture_state(&cl, 9, &tf, 0x40, &dirty, 7, 2);
		CHECK(cl == 5 && tf == 0x40 && dirty == 7);
		dirty = 0;
		cl = 5;
		tf = 0x60;
		rr5_render_restore_texture_state(&cl, 9, &tf, 0x40, &dirty, 7, 1);
		CHECK(cl == 9 && tf == 0x60 && dirty == 7);
		dirty = 0;
		cl = 5;
		tf = 0x60;
		rr5_render_restore_texture_state(&cl, 9, &tf, 0x40, &dirty, 7, 3);
		CHECK(cl == 9 && tf == 0x40 && dirty == 7);
		dirty = 0;
		cl = 5;
		tf = 0x60;
		rr5_render_restore_texture_state(&cl, 9, &tf, 0x40, &dirty, 7, 0);
		CHECK(cl == 5 && tf == 0x60 && dirty == 0);
	}
	ram = (unsigned char *)calloc(1, 0x400000);
	CHECK(ram != NULL);
	if (!ram)
		return failed;
	for (g = 0; g < 3; g++)
		for (m = 0; m < 2; m++)
			for (o = 0; o < 2; o++)
			{
				CHECK(lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 1, outputs[o], &d) == (int)m + 1);
				CHECK(d.width == (o ? 720u : 640u) && d.height == 480);
				CHECK(d.pitch >= d.width && !(d.pitch & 63));
				CHECK(d.colour_psm == 0 && d.depth_psm == (m ? 0x30u : 0x31u));
				CHECK(d.stock_millihz == (g == 2 ? 50000u : 59940u));
				CHECK(d.memory_bytes == 1024u * 8192u);
				for (b = 0; b < 2; b++)
					for (i = 0; i < d.pages_per_buffer; i++)
					{
						uint64_t normalized;
						unsigned native_page;
						texture = (o ? 0x20035409a1360000ull : 0x20035409a1350000ull) |
								  ((b ? 8960u : 0u) + i * 32u);
						CHECK(rr5_render_full_lookup(texture, d.width));
						CHECK(rr5_render_texture_base(texture, d.width) == d.colour_page[b] * 32u + i * 32u);
						CHECK(!rr5_render_colour_lookup(texture, 15, &native_page));
						normalized = texture & ~(((uint64_t)7 << 34) | ((uint64_t)7 << 61));
						CHECK(rr5_render_texture_base(normalized, d.width) == d.colour_page[b] * 32u + i * 32u);
						CHECK(!rr5_render_full_lookup(texture ^ 1u, d.width));
						CHECK(!rr5_render_full_lookup(texture ^ ((uint64_t)1 << 14), d.width));
						CHECK(!rr5_render_full_lookup(texture ^ ((uint64_t)1 << 26), d.width));
						CHECK(!rr5_render_full_lookup(texture ^ ((uint64_t)1 << 30), d.width));
						CHECK(!rr5_render_full_lookup(texture, o ? 640 : 720));
						CHECK(!rr5_render_full_lookup(texture, 0));
					}
				texture = (o ? 0x20035409a1360000ull : 0x20035409a1350000ull) | (d.pages_per_buffer * 32u);
				CHECK(!rr5_render_full_lookup(texture, d.width));

				memset(raw, 0, sizeof(raw));
				raw[0] = ((uint64_t)8 << 30) | ((uint64_t)10 << 26) | ((uint64_t)10 << 14);
				raw[6] = ((uint64_t)223 << 48) | ((uint64_t)639 << 16);
				raw[10] = ((uint64_t)0xdeadbeefu << 32) | 0x000a0046u;
				raw[11] = (uint64_t)0x13100008cu;
				rr5_render_context(view, raw, d.width, d.mode);
				CHECK(((unsigned)view[10] & 1023u) == d.colour_page[1]);
				CHECK((unsigned)(view[10] >> 32) == 0xdeadbeefu);
				CHECK(((unsigned)view[11] & 1023u) == d.depth_page);
				CHECK(((unsigned)(view[11] >> 24) & 63u) == d.depth_psm);
				CHECK((view[11] >> 32) == 1); /* preserve ZMSK */
				CHECK(((view[6] >> 16) & 2047u) == d.width - 1);
				CHECK(((view[6] >> 48) & 2047u) == d.height - 1);
				CHECK(rr5_render_texture_base(view[0], d.width) == d.colour_page[0] * 32u);
				CHECK(rr5_render_texture_base(view[0], 0) == 0); /* native key retained */
				CHECK(((view[0] >> 30) & 15u) == 9);
				raw[11] &= ~((uint64_t)0x30 << 24); /* PGS stores the four-bit Z format. */
				rr5_render_context(view, raw, d.width, d.mode);
				CHECK(((view[11] >> 24) & 15u) == (m ? 0u : 1u));
				raw[10] = (uint64_t)0xff000000310a008cu;
				CHECK(rr5_render_depth_target(raw[10]));
				rr5_render_context(view, raw, d.width, d.mode);
				CHECK(((unsigned)view[10] & 1023u) == d.depth_page);
				CHECK(((view[10] >> 24) & 63u) == d.depth_psm);
				CHECK((view[10] >> 32) == (m ? 0u : 0xff000000u));
				CHECK(((view[6] >> 48) & 2047u) == 479);
				CHECK(((unsigned)view[11] & 1023u) == d.depth_page);
				texture = ((uint64_t)0x1b << 20) | 140u * 32u | ((uint64_t)1 << 61);
				CHECK(rr5_render_texture(texture, d.width) == texture); /* high-byte atlas stays native */
				CHECK(rr5_render_texture_base(texture, d.width) == 140u * 32u);
				for (b = 0; b < 3; b++)
				{
					texture = ((uint64_t)high_formats[b] << 20) | 2240u |
						((uint64_t)10 << 14) | ((uint64_t)8 << 30) | ((uint64_t)3 << 61);
					dispfb = rr5_render_texture(texture, d.width);
					CHECK(rr5_render_frame_texture(texture));
					CHECK(rr5_render_texture_base(dispfb, d.width) == d.colour_page[1] * 32u);
					CHECK((dispfb >> 61) == 3); /* indexed CLUT operation is preserved */
					CHECK(((dispfb >> 30) & 15u) == 9);
				}
				dispfb = rr5_render_dispfb(70u | ((uint64_t)10 << 9), d.width);
				CHECK(((unsigned)dispfb & 511u) == (d.colour_page[1] & 511u));
				CHECK(((dispfb >> 20) & 1u) == 1);
				rr5_render_context(view, raw, d.width, 0);
				CHECK(!memcmp(raw, view, sizeof(raw)));
				for (i = 0; i <= 224; i++)
				{
					CHECK(rr5_render_scale((int32_t)i * 16, 480, 224) ==
						-rr5_render_scale(-(int32_t)i * 16, 480, 224));
					CHECK(rr5_render_scale((int32_t)i * 16, 480, 224) <= 480 * 16);
				}
				memset(used, 0, sizeof(used));
				/* Three swizzled 32-bit storage footprints; Z24 occupies
				 * the same pages as Z32. Cable's depth wraps in eight MiB.
				 * Neither the other targets nor stock texture pages may
				 * be touched, including the depth allocation's high byte. */
				for (b = 0; b < 3; b++)
					for (i = 0; i < d.pages_per_buffer; i++)
					{
						p = ((b < 2 ? d.colour_page[b] : d.depth_page) + i) & 1023;
						CHECK(!used[p] && !(p >= 140 && p < 512));
						used[p] = 1;
					}
				put32(ram + d.flip_entry, d.flip_word[0]);
				put32(ram + d.flip_entry + 4, d.flip_word[1]);
				put32(ram + d.half_line, 0x10600004u);
				put32(ram + d.overlay_entry, 0x00023140u);
				put32(ram + d.overlay_entry + 0x38, 0x3c031d35u);
				put32(ram + d.overlay_entry + 0xb4, 0x29022800u);
				put32(ram + d.overlay_entry + 0x160, 0x28620e00u);
				CHECK(lrps2_rr5_display_original(&d, ram, 0x400000));
				CHECK(!lrps2_rr5_display_original(&d, ram, d.overlay_entry + 0x163));
				for (i = 0; i < 4; i++)
				{
					static const unsigned offsets[] = {0, 0x38, 0xb4, 0x160};
					ram[d.overlay_entry + offsets[i]] ^= 1;
					CHECK(!lrps2_rr5_display_original(&d, ram, 0x400000));
					ram[d.overlay_entry + offsets[i]] ^= 1;
				}
				CHECK(!lrps2_rr5_display_original(&d, ram, d.flip_entry + 7));
				CHECK(!lrps2_rr5_display_original(&d, ram, d.half_line + 3));

				resume_ram = ram;
				resume_count = 0;
				ram[d.overlay_entry + 0x160] ^= 1;
				CHECK(!lrps2_rr5_display_resume(&d, ram, 0x400000, resume_write));
				CHECK(!resume_count);
				ram[d.overlay_entry + 0x160] ^= 1;
				CHECK(lrps2_rr5_display_resume(&d, ram, 0x400000, resume_write));
				CHECK(resume_count == (o ? 4u : 3u));
				resume_count = 0;
				CHECK(lrps2_rr5_display_resume(&d, ram, 0x400000, resume_write));
				CHECK(!resume_count);
				ram[d.flip_entry] ^= 1;
				CHECK(!lrps2_rr5_display_original(&d, ram, 0x400000));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g] ^ 1, modes[m], 1, outputs[o], &d));
				CHECK(!memcmp(&d, &empty, sizeof(d)));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 0, outputs[o], &d));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], "OFF", 1, outputs[o], &d));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], "enabled", 1, outputs[o], &d));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 1, "unknown", &d));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 1, "Stock", &d));
				/* Use Tekken's shared Display Output Hint vocabulary.
				 * The removed per-game selector must not select a mode. */
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 1, "VESA", &d));
				CHECK(!lrps2_rr5_display_request(serials[g], crcs[g], modes[m], 1, "Cable", &d));
			}
	CHECK(!lrps2_rr5_display_request(NULL, 0, "AUTO", 1, "Progressive (VESA)", &d));
	CHECK(!lrps2_rr5_display_request(serials[0], crcs[0], NULL, 1, "Progressive (VESA)", &d));
	CHECK(!lrps2_rr5_display_request(serials[0], crcs[0], "AUTO", 1, NULL, &d));
	CHECK(!lrps2_rr5_display_request(serials[0], crcs[0], "AUTO", 1, "Progressive (VESA)", NULL));
	CHECK(!lrps2_rr5_display_original(NULL, ram, 0x400000));
	for (p = 0; p < 1024; p++)
		for (i = 0; i < 64; i++)
		{
			const uint32_t f = p | (i << 16) | 0x15000000u;
			const uint32_t d = (p & 511u) | ((p & 512u) << 11) | (i << 9) | 0x00018000u;
			CHECK(gs_frame_page_decode(f, 4194304u) == (p & 511u));
			CHECK(gs_frame_page_decode(f, 8388608u) == p);
			CHECK(gs_display_page_decode(d, 4194304u) == (p & 511u));
			CHECK(gs_display_page_decode(d, 8388608u) == p);
			CHECK(gs_frame_compatible_decode(f, f ^ 512u, 4194304u));
			CHECK(!gs_frame_compatible_decode(f, f ^ 512u, 8388608u));
			CHECK(!gs_frame_compatible_decode(f, f ^ 0x10000u, 8388608u));
			CHECK(gs_frame_compatible_decode(f, f ^ 0xc0000000u, 8388608u));
		}
	free(ram);
	return failed;
}
