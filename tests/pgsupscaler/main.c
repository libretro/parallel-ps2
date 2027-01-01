/* What paraLLEl-GS tells a frontend's temporal upscaler (pgs_upscaler.c)
 * against scenes whose motion is known: a textured mesh that turns and
 * moves in perspective, drawn into the shown buffer, into two in turn,
 * and into one that is copied to it in strips; with a part of it left
 * out or added each frame; sprites over it, a depth cleared halfway, a
 * pass on another buffer under the same depth, and a cut.
 *
 * With "bench": the time a frame of 20000 triangles takes. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pgs_upscaler.h"
#include "shaders/data_structures.h"

#define FBP_SHOWN 0u
#define FBP_OTHER 70u
#define FBP_DRAWN 140u
#define FBP_GLOW 280u
#define ZBP 210u
static int grid = 16;
#define GRID grid

static pgs_upscaler_triangle out[PGS_UPSCALER_MAX_TRIANGLES];
static unsigned failures;

#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL (%d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static uint64_t bits(uint64_t v, unsigned at)
{
	return v << at;
}

/* A state: 640x448, 32-bit colour, 24-bit depth */
static pgs_upscaler_state make_state(uint32_t fbp, uint32_t prim, uint32_t tbp, int ztst, int zmsk)
{
	pgs_upscaler_state s;
	memset(&s, 0, sizeof(s));
	s.frame = fbp | bits(10, 16);
	s.zbuf = ZBP | bits(1, 24) | bits((uint64_t)zmsk, 32);
	s.test = bits(1, 16) | bits((uint64_t)ztst, 17);
	s.alpha = 0x44;
	s.tex0 = tbp | bits(10, 14) | bits(8, 26) | bits(8, 30);
	s.scissor = bits(639, 16) | bits(447, 48);
	s.prim = prim;
	return s;
}

typedef struct camera
{
	double angle, x, y, z;
} camera;

/* A point of the mesh on the screen: x, y in pixels, 1/w in *@q */
static void project(const camera *c, double mx, double my, double *x, double *y, double *q)
{
	const double wx = mx * cos(c->angle), wz = mx * sin(c->angle) + 6.0 + c->z;
	*q = 1.0 / wz;
	*x = 320.0 + 400.0 * (wx + c->x) * *q;
	*y = 224.0 + 400.0 * (my + c->y) * *q;
}

/* The mesh drawn as @c sees it, less the rows from @skip0 to @skip1; as
 * lists of triangles. */
static void draw_mesh(pgs_upscaler *u, const camera *c, uint32_t fbp, uint32_t tbp, int skip0, int skip1, double depth)
{
	const pgs_upscaler_state s = make_state(fbp, 3 | (1 << 3) | (1 << 4), tbp, 2, 0);
	static const int corners[2][3][2] = { { { 0, 0 }, { 1, 0 }, { 0, 1 } }, { { 1, 0 }, { 1, 1 }, { 0, 1 } } };
	int i, j, t, k;
	for (j = 0; j < GRID; j++)
	{
		if (j >= skip0 && j < skip1)
			continue;
		for (i = 0; i < GRID; i++)
			for (t = 0; t < 2; t++)
			{
				pgs_upscaler_vertex v[3];
				int32_t jitter[2];
				for (k = 0; k < 3; k++)
				{
					const int gi = i + corners[t][k][0], gj = j + corners[t][k][1];
					double x, y, q;
					project(c, (gi - GRID * 0.5) * 4.0 / GRID, (gj - GRID * 0.5) * 4.0 / GRID, &x, &y, &q);
					v[k].x = (int32_t)floor(x * 16.0 + 0.5);
					v[k].y = (int32_t)floor(y * 16.0 + 0.5);
					v[k].z = (uint32_t)(q * depth * 16777215.0);
					v[k].q = (float)q;
					/* (as a game's: s and t come divided) */
					v[k].u = (float)((float)(gi * 16 * q) / (float)q);
					v[k].v = (float)((float)(gj * 16 * q) / (float)q);
				}
				pgs_upscaler_draw(u, &s, v, PGS_UPSCALER_TRIANGLE, jitter);
			}
	}
}

static void draw_sprite(pgs_upscaler *u, const pgs_upscaler_state *s, int x0, int y0, int x1, int y1, float u0, float v0,
	float u1, float v1, uint32_t z, int32_t *jitter)
{
	pgs_upscaler_vertex v[2];
	memset(v, 0, sizeof(v));
	v[0].x = x0 * 16;
	v[0].y = y0 * 16;
	v[1].x = x1 * 16;
	v[1].y = y1 * 16;
	v[0].u = u0;
	v[0].v = v0;
	v[1].u = u1;
	v[1].v = v1;
	v[0].z = v[1].z = z;
	v[0].q = v[1].q = 1.0f;
	pgs_upscaler_draw(u, s, v, PGS_UPSCALER_SPRITE, jitter);
}

static void clear_frame(pgs_upscaler *u, uint32_t fbp)
{
	const pgs_upscaler_state s = make_state(fbp, 6, 0, 1, 0);
	int32_t jitter[2];
	draw_sprite(u, &s, 0, 0, 640, 448, 0, 0, 0, 0, 0, jitter);
	CHECK(!jitter[0] && !jitter[1], "a clear was jittered");
}

/* @from copied to @to in strips of 64 pixels, as games do */
static void copy_frame(pgs_upscaler *u, uint32_t from, uint32_t to)
{
	const pgs_upscaler_state s = make_state(to, 6 | (1 << 4) | (1 << 8), from * 32, 1, 1);
	static unsigned copies;
	int32_t jitter[2];
	int x;
	/* (texture coordinates on the texels' corners or their middles) */
	const float half = (copies++ & 1) ? 0.5f : 0.0f;
	for (x = 0; x < 640; x += 64)
	{
		draw_sprite(u, &s, x, 0, x + 64, 448, (float)x + half, half, (float)(x + 64) + half, 448.0f + half, 0, jitter);
		CHECK(!jitter[0] && !jitter[1], "a copy was jittered");
	}
}

/* Where the point of @t at the middle of its corners was, by the pass's
 * arithmetic, against where the mesh's point there was as @before saw it.
 * Returns the error in pixels. */
static double motion_error(const pgs_upscaler_triangle *t, const pgs_upscaler_frame *f, const camera *now,
	const camera *before, double scale)
{
	static const double w[3] = { 0.5, 0.3, 0.2 };
	double x = 0, y = 0, px = 0, py = 0, pw = 0, mx, my, bx, by, q, a, sx, sy;
	unsigned k;
	for (k = 0; k < 3; k++)
	{
		x += w[k] * t->pos[k][0];
		y += w[k] * t->pos[k][1];
		px += w[k] * t->prev[k][0];
		py += w[k] * t->prev[k][1];
		pw += w[k] * t->prev[k][2];
	}
	/* the pixel back to the mesh: sx = (mx cos a + x) / (mx sin a + 6 + z) */
	sx = ((x - f->jitter_x - 0.5) / scale - 320.0) / 400.0;
	sy = ((y - f->jitter_y - 0.5) / scale - 224.0) / 400.0;
	a = now->angle;
	mx = (sx * (6.0 + now->z) - now->x) / (cos(a) - sx * sin(a));
	my = sy * (mx * sin(a) + 6.0 + now->z) - now->y;
	project(before, mx, my, &bx, &by, &q);
	bx = px / pw - 0.5 - bx * scale;
	by = py / pw - 0.5 - by * scale;
	return sqrt(bx * bx + by * by);
}

/* Frames of the mesh drawn as @mode says; every triangle's motion against
 * the camera's. */
enum { ONE_BUFFER = 0, TWO_BUFFERS, COPIED, MODES };

static void test_motion(int mode, int scale_log2, int cull, int hud)
{
	static const char *const names[MODES] = { "one buffer", "two buffers", "copied" };
	pgs_upscaler *u = pgs_upscaler_new();
	camera now, before;
	double worst = 0.0, sum = 0.0;
	unsigned long checked = 0, wrong = 0;
	int frame, jittered = 0;
	const double scale = (double)(1 << scale_log2);

	memset(&now, 0, sizeof(now));
	before = now;
	pgs_upscaler_configure(u, (uint32_t)scale_log2, (uint32_t)scale_log2, 8);
	for (frame = 0; frame < 24; frame++)
	{
		const uint32_t shown = mode == TWO_BUFFERS && (frame & 1) ? FBP_OTHER : FBP_SHOWN;
		const uint32_t drawn = mode == COPIED ? FBP_DRAWN : shown;
		/* textures sent to another address every other frame */
		const uint32_t tbp = 0x3000u;
		const int skip0 = cull ? (frame * 5) % GRID : 0, skip1 = cull ? skip0 + 1 + frame % 4 : 0;
		pgs_upscaler_map map;
		pgs_upscaler_frame f;
		uint32_t i, meshes = 0;
		int known;

		clear_frame(u, drawn);
		draw_mesh(u, &now, drawn, tbp, skip0, skip1, 0.9);
		if (mode == COPIED)
			copy_frame(u, FBP_DRAWN, shown);
		if (hud)
		{
			const pgs_upscaler_state s = make_state(shown, 6 | (1 << 4) | (1 << 6) | (1 << 8), 0x3100, 1, 1);
			int32_t jitter[2];
			for (i = 0; i < 8; i++)
			{
				draw_sprite(u, &s, 40 + 20 * (int)i, 400, 56 + 20 * (int)i, 416, 16.0f * (float)i, 0.0f,
				            16.0f * (float)i + 16.0f, 16.0f, 0, jitter);
				CHECK(!jitter[0] && !jitter[1], "text was jittered");
			}
		}
		memset(&map, 0, sizeof(map));
		map.fbp = shown;
		map.scale_x = map.scale_y = (float)scale;
		map.width = 640u << scale_log2;
		map.height = 448u << scale_log2;
		known = pgs_upscaler_show(u, &map, 1, out, &f);
		if (frame >= 4)
		{
			CHECK(known, "%s: frame %d not known", names[mode], frame);
			CHECK(!f.reset, "%s: frame %d a reset", names[mode], frame);
			CHECK(fabs(f.jitter_x) <= 0.5 && fabs(f.jitter_y) <= 0.5, "jitter %g %g", f.jitter_x, f.jitter_y);
			if (f.jitter_x != 0.0f || f.jitter_y != 0.0f)
				jittered++;
			for (i = 0; i < f.triangles; i++)
			{
				double e;
				if (!(out[i].flags & PGS_UPSCALER_TRI_DEPTH_WRITE))
				{
					/* the text stands still, where it is */
					unsigned k;
					for (k = 0; k < 3; k++)
						CHECK(fabs(out[i].prev[k][0] + f.jitter_x - out[i].pos[k][0]) < 0.001 &&
						      fabs(out[i].prev[k][1] + f.jitter_y - out[i].pos[k][1]) < 0.001, "the text moved");
					continue;
				}
				meshes++;
				e = motion_error(&out[i], &f, &now, &before, scale);
				checked++;
				sum += e;
				if (e > worst)
					worst = e;
				/* (vertices are to 1/16 pixel, twice) */
				if (e > 0.2 * scale)
					wrong++;
			}
			if (GRID == 16)
				CHECK(meshes >= 2u * (unsigned)GRID * (unsigned)(cull ? GRID - 6 : GRID - 2), "%s: %u triangles", names[mode], meshes);
		}
		before = now;
		now.angle += 0.03;
		now.x += 0.04 * sin(frame * 0.7);
		now.y += 0.03;
		now.z -= 0.08;
	}
	/* (rows culled the frame before have nothing to be matched with, and
	 * move as those before them) */
	CHECK(wrong * 100 <= checked * (cull ? 25u : 0u), "%s, scale %d%s: %lu of %lu triangles' motion wrong, the worst by %g",
	      names[mode], 1 << scale_log2, cull ? ", culled" : "", wrong, checked, worst);
	CHECK(jittered >= 16, "%s: %d frames of 20 jittered", names[mode], jittered);
	printf("  %s%s%s, %d a side, at %dx: %lu triangles, %lu off, mean error %.3f pixels, worst %.3f\n", names[mode],
	       cull ? ", rows left out" : "", hud ? ", text over it" : "", GRID, 1 << scale_log2, checked, wrong, sum / (double)checked,
	       worst);
	pgs_upscaler_free(u);
}

/* The jitter given is a Halton sequence around no offset, as long as was
 * asked for, and what the frame is said to have been drawn with. */
static void test_jitter(void)
{
	pgs_upscaler *u = pgs_upscaler_new();
	double sum_x = 0, sum_y = 0;
	int32_t first[2] = { 0, 0 };
	unsigned frame, distinct = 0;
	int seen[17][17];
	memset(seen, 0, sizeof(seen));
	pgs_upscaler_configure(u, 0, 0, 16);
	for (frame = 0; frame < 34; frame++)
	{
		const pgs_upscaler_state s = make_state(FBP_SHOWN, 3, 0, 2, 0);
		pgs_upscaler_vertex v[3];
		int32_t jitter[2], again[2];
		pgs_upscaler_map map;
		pgs_upscaler_frame f;
		memset(v, 0, sizeof(v));
		v[1].x = 100 * 16;
		v[2].y = 100 * 16;
		pgs_upscaler_draw(u, &s, v, PGS_UPSCALER_TRIANGLE, jitter);
		pgs_upscaler_draw(u, &s, v, PGS_UPSCALER_LINE, again);
		CHECK(jitter[0] == again[0] && jitter[1] == again[1], "a frame's jitter changed within it");
		memset(&map, 0, sizeof(map));
		map.scale_x = map.scale_y = 1.0f;
		map.width = 640;
		map.height = 448;
		pgs_upscaler_show(u, &map, 1, out, &f);
		if (!frame)
			continue;
		CHECK(f.jitter_x * 16.0f == (float)jitter[0] && f.jitter_y * 16.0f == (float)jitter[1], "jitter told wrong");
		CHECK(jitter[0] >= -8 && jitter[0] <= 8 && jitter[1] >= -8 && jitter[1] <= 8, "jitter too far");
		if (frame == 1)
			memcpy(first, jitter, sizeof(first));
		if (frame == 17)
			CHECK(first[0] == jitter[0] && first[1] == jitter[1], "the sequence is not 16 long");
		if (frame <= 16)
		{
			sum_x += jitter[0];
			sum_y += jitter[1];
			if (!seen[jitter[0] + 8][jitter[1] + 8]++)
				distinct++;
		}
	}
	CHECK(distinct == 16, "%u offsets of 16", distinct);
	CHECK(fabs(sum_x / 16) <= 1.0 && fabs(sum_y / 16) <= 1.0, "off centre: %g %g", sum_x / 16, sum_y / 16);
	pgs_upscaler_free(u);
}

/* What is drawn after a depth clear is in front; a glow drawn elsewhere
 * under the picture's depth moves with it; a cut and an unknown picture
 * are said to be. */
static void test_rest(void)
{
	pgs_upscaler *u = pgs_upscaler_new();
	pgs_upscaler_map map;
	pgs_upscaler_frame f;
	camera c;
	unsigned frame, i;
	memset(&c, 0, sizeof(c));
	memset(&map, 0, sizeof(map));
	map.scale_x = map.scale_y = 1.0f;
	map.width = 640;
	map.height = 448;
	pgs_upscaler_configure(u, 0, 0, 8);
	CHECK(!pgs_upscaler_show(u, &map, 1, out, &f), "a picture with nothing drawn is known");
	for (frame = 0; frame < 3; frame++)
	{
		const pgs_upscaler_state tri = make_state(FBP_SHOWN, 3, 0, 2, 0), glow = make_state(FBP_GLOW, 3, 0, 2, 1);
		const pgs_upscaler_state smoke = make_state(FBP_SHOWN, 3 | (1 << 6), 0, 2, 1);
		const pgs_upscaler_state fade = make_state(FBP_SHOWN, 6 | (1 << 6), 0, 1, 1);
		pgs_upscaler_vertex v[3];
		int32_t jitter[2], there[2];
		float nearest = 0.0f;
		uint32_t meshes = 2u * (unsigned)(GRID * GRID);
		clear_frame(u, FBP_SHOWN);
		draw_mesh(u, &c, FBP_SHOWN, 0x3000, 0, 0, 5.0);
		memset(v, 0, sizeof(v));
		v[0].z = v[1].z = v[2].z = 100;
		v[1].x = 640 * 16;
		v[2].y = 448 * 16;
		pgs_upscaler_draw(u, &smoke, v, PGS_UPSCALER_TRIANGLE, jitter);
		pgs_upscaler_draw(u, &glow, v, PGS_UPSCALER_TRIANGLE, there);
		CHECK(jitter[0] == there[0] && jitter[1] == there[1], "a pass under the same depth jittered apart");
		clear_frame(u, FBP_SHOWN);
		/* (a cockpit, far in its own depth) */
		pgs_upscaler_draw(u, &tri, v, PGS_UPSCALER_TRIANGLE, jitter);
		draw_sprite(u, &fade, 0, 0, 640, 448, 0, 0, 0, 0, 0, there);
		CHECK(pgs_upscaler_show(u, &map, 1, out, &f), "frame %u not known", frame);
		CHECK(f.reset == (frame == 0), "frame %u: reset %d", frame, f.reset);
		CHECK(f.triangles == meshes + 2 && f.translucent == 1, "%u triangles, %u translucent", f.triangles, f.translucent);
		for (i = 0; i < meshes; i++)
			if (out[i].pos[0][2] > nearest)
				nearest = out[i].pos[0][2];
		CHECK(out[f.triangles - 1].pos[0][2] > nearest && nearest > 0.0f && out[f.triangles - 1].pos[0][2] <= 1.0f,
		      "a cockpit at %g behind %g", out[f.triangles - 1].pos[0][2], nearest);
		CHECK(out[meshes].flags == (PGS_UPSCALER_TRI_DEPTH_TEST | PGS_UPSCALER_TRI_TRANSLUCENT |
		      (frame ? PGS_UPSCALER_TRI_MOTION : 0u)), "smoke: flags %x", out[meshes].flags);
	}
	/* the same picture again stands still, with its jitter */
	{
		const float jx = f.jitter_x, jy = f.jitter_y;
		CHECK(pgs_upscaler_show(u, &map, 1, out, &f) && f.jitter_x == jx && f.jitter_y == jy, "a repeat jittered apart");
		CHECK(!f.reset, "a repeat a reset");
	}
	pgs_upscaler_reset(u);
	clear_frame(u, FBP_SHOWN);
	draw_mesh(u, &c, FBP_SHOWN, 0x3000, 0, 0, 0.9);
	CHECK(pgs_upscaler_show(u, &map, 1, out, &f) && f.reset, "no reset after one");
	pgs_upscaler_free(u);
}

/* A new glyph from the same atlas is not a moving copy of the old one. */
static void test_glyph(void)
{
	pgs_upscaler *u = pgs_upscaler_new();
	const pgs_upscaler_state text = make_state(FBP_SHOWN, 6 | (1 << 4), 0x3000, 1, 1);
	pgs_upscaler_map map;
	pgs_upscaler_frame f;
	int32_t jitter[2];
	unsigned frame;
	memset(&map, 0, sizeof(map));
	map.fbp = FBP_SHOWN;
	map.scale_x = map.scale_y = 1.0f;
	map.width = 640;
	map.height = 448;
	pgs_upscaler_configure(u, 0, 0, 8);
	pgs_upscaler_show(u, &map, 1, out, &f);
	for (frame = 0; frame < 3; frame++)
	{
		int x = frame ? 42 : 40;
		float at = frame ? 16.0f : 0.0f;
		clear_frame(u, FBP_SHOWN);
		draw_sprite(u, &text, x, 20, x + 12, 36, at, 0, at + 12, 16, 1, jitter);
		CHECK(!jitter[0] && !jitter[1], "jittered text");
		CHECK(pgs_upscaler_show(u, &map, 1, out, &f) && f.triangles == 2, "missing glyph");
		CHECK(f.translucent == (frame == 1 ? 2u : 0u), "glyph mask on frame %u", frame);
	}
	pgs_upscaler_free(u);
}

static void test_factor(void)
{
	pgs_upscaler_range r;
	memset(&r, 0, sizeof(r));
	r.want_width = 1920;
	r.want_height = 1080;
	r.min_width = 1280;
	r.min_height = 720;
	r.max_width = 3840;
	r.max_height = 2160;
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, -1) == 1, "1080p input: wasted 4x grid");
	r.want_height = 1600;
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, -1) == 2, "taller input: not 4x");
	r.want_width = 2417;
	r.want_height = 1359;
	CHECK(pgs_upscaler_factor(&r, 720, 480, 2, -1) == 2, "720-wide progressive quality input");
	r.want_width = 2560;
	r.want_height = 1440;
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, -1) == 2, "quality input: not 4x");
	CHECK(pgs_upscaler_factor(&r, 640, 448, 1, -1) == 1, "2x at most: not 2x");
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, 1) == 1, "what fits does not stand");
	CHECK(pgs_upscaler_factor(&r, 640, 448, 0, -1) == -1, "640 fits");
	r.want_width = 1280;
	r.want_height = 896;
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, -1) == 1, "1280 wanted: not 2x");
	r.max_height = 800;
	CHECK(pgs_upscaler_factor(&r, 640, 448, 2, 2) == -1, "too tall fits");
}

/* The LOD bias: from what the upscaler asks for, and in a primitive's
 * words */
static void test_lod(void)
{
	/* K 12 bits from 3, L 2 from 1, fixed 0; the mag filter and the
	 * levels as shaders/data_structures.h has them */
	const uint32_t linear = TEX_SAMPLER_MAG_LINEAR_BIT, mips = 3u << TEX_MAX_MIP_LEVEL_OFFSET;
	int k, bias;
	CHECK(pgs_upscaler_lod_bias(-2.0f, 1280, 640) == -48, "2x of 2x: %d", pgs_upscaler_lod_bias(-2.0f, 1280, 640));
	CHECK(pgs_upscaler_lod_bias(-1.0f, 640, 640) == -16, "native: %d", pgs_upscaler_lod_bias(-1.0f, 640, 640));
	CHECK(pgs_upscaler_lod_bias(1.0f, 640, 640) == 0, "blurrier");
	CHECK(pgs_upscaler_lod_bias(-100.0f, 640, 640) == -128, "no end to it");
	for (k = -2048; k < 2048; k++)
		for (bias = -128; bias <= 0; bias += 16)
		{
			const uint32_t rest = (2u << TEX2_L_OFFSET) | (5u << 16);
			const uint32_t tex2 = rest | (((uint32_t)k & 4095u) << TEX2_K_OFFSET);
			const int want = k + bias < -2048 ? -2048 : k + bias;
			const uint32_t got = pgs_upscaler_lod(linear | mips, tex2, bias);
			CHECK(got == (rest | (((uint32_t)want & 4095u) << TEX2_K_OFFSET)), "K %d by %d: %x", k, bias, got);
			CHECK(pgs_upscaler_lod(mips, tex2, bias) == tex2, "a nearest magnification biased");
			CHECK(pgs_upscaler_lod(linear, tex2, bias) == tex2, "a texture of one level biased");
			CHECK(pgs_upscaler_lod(linear | mips, tex2 | 1u, bias) == (tex2 | 1u), "a fixed LOD biased");
		}
}

static void bench(void)
{
	pgs_upscaler *u = pgs_upscaler_new();
	pgs_upscaler_map map;
	pgs_upscaler_frame f;
	camera c;
	clock_t draw = 0, show = 0, t;
	int frame, k;
	unsigned long triangles = 0;
	memset(&c, 0, sizeof(c));
	memset(&map, 0, sizeof(map));
	map.scale_x = map.scale_y = 2.0f;
	map.width = 1280;
	map.height = 896;
	pgs_upscaler_configure(u, 1, 1, 8);
	for (frame = 0; frame < 100; frame++)
	{
		t = clock();
		clear_frame(u, FBP_SHOWN);
		for (k = 0; k < 40; k++)
			draw_mesh(u, &c, FBP_SHOWN, 0x3000, k & 7, (k & 7) + (frame & 1), 0.9);
		draw += clock() - t;
		t = clock();
		pgs_upscaler_show(u, &map, 1, out, &f);
		show += clock() - t;
		triangles += f.triangles;
		c.angle += 0.01;
	}
	printf("  %lu triangles a frame: %.2f ms to draw (the scene's own arithmetic too), %.2f ms to show\n", triangles / 100,
	       1000.0 * (double)draw / CLOCKS_PER_SEC / 100, 1000.0 * (double)show / CLOCKS_PER_SEC / 100);
	pgs_upscaler_free(u);
}

/* A large mesh of one state whose texture coordinates are others each
 * frame (a reflection): none is found by them. The work is to grow with
 * the mesh, not with its square, which took a fifth of a second a frame. */
static void test_changing_coordinates(void)
{
	enum { COUNT = 12000, FRAMES = 12 };
	pgs_upscaler *u = pgs_upscaler_new();
	pgs_upscaler_triangle *out = (pgs_upscaler_triangle *)malloc(PGS_UPSCALER_MAX_TRIANGLES * sizeof(*out));
	const pgs_upscaler_state s = make_state(0, 3u | (1u << 4) | (1u << 8), 0x2000, 2, 0);
	pgs_upscaler_frame f;
	pgs_upscaler_map m;
	double seconds;
	clock_t start;
	unsigned wrong = 0;
	int frame, i, k;

	memset(&m, 0, sizeof(m));
	m.scale_x = m.scale_y = 1.0f;
	m.width = 640;
	m.height = 448;
	pgs_upscaler_configure(u, 0, 0, 8);
	start = clock();
	for (frame = 0; frame < FRAMES; frame++)
	{
		for (i = 0; i < COUNT; i++)
		{
			const int x = (i * 37) % 560 + frame * 3, y = (i * 91) % 400;
			pgs_upscaler_vertex v[3];
			int32_t jitter[2];
			for (k = 0; k < 3; k++)
			{
				v[k].x = (x + (k == 1 ? 6 + i % 17 : 0)) * 16;
				v[k].y = (y + (k == 2 ? 6 + i % 19 : 0)) * 16;
				v[k].z = 1000u + (uint32_t)i;
				v[k].u = (float)((i * 7 + k * 3) % 1000 + 1000 * frame);
				v[k].v = (float)(i % 997 + k);
				v[k].q = 1.0f;
			}
			pgs_upscaler_draw(u, &s, v, PGS_UPSCALER_TRIANGLE, jitter);
		}
		if (!pgs_upscaler_show(u, &m, 1, out, &f) || frame < 2)
			continue;
		for (i = 0; i < (int)f.triangles; i++)
			if (fabs(out[i].pos[0][0] - f.jitter_x - out[i].prev[0][0] / out[i].prev[0][2] - 3.0) > 0.01)
				wrong++;
	}
	seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
	printf("  %d triangles whose coordinates change: %u off, %.1f ms a frame\n", (int)COUNT, wrong,
	       seconds * 1000.0 / FRAMES);
	if (wrong > (FRAMES - 2) * COUNT / 50 || seconds > 1.0)
		failures++;
	free(out);
	pgs_upscaler_free(u);
}

int main(int argc, char **argv)
{
	int mode, scale;
	if (argc > 1 && !strcmp(argv[1], "bench"))
	{
		bench();
		return 0;
	}
	for (mode = 0; mode < MODES; mode++)
		for (scale = 0; scale < 3; scale++)
			test_motion(mode, scale, 0, scale == 1);
	for (mode = 0; mode < MODES; mode++)
		test_motion(mode, 1, 1, 1);
	/* triangles a screen across: where a pixel was is not straight between
	 * their corners */
	grid = 2;
	for (scale = 0; scale < 3; scale++)
		test_motion(COPIED, scale, 0, 1);
	grid = 16;
	test_jitter();
	test_rest();
	test_glyph();
	test_factor();
	test_lod();
	test_changing_coordinates();
	printf(failures ? "pgsupscaler: FAIL: %u\n" : "pgsupscaler: matcher ok (%u)\n", failures);
	return failures != 0;
}
