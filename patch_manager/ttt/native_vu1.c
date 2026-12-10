/* Whole VU1 mesh and two-matrix skinning batches, identified by microcode.
 * The VU owner borrows inputs and matrices until this call returns. Output
 * goes directly to architectural VU memory. The existing GIF snapshot stays:
 * the asynchronous GS consumer can outlive the next reuse of this buffer.
 */
#include "native_vu1.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64)
#define TTT_VU1_NATIVE 1
/* 225 input quadwords, a six-quadword header, five per vertex. */
#define TTT_VU1_MAX_VERTICES ((225u - 6u) / 5u)
#define TTT_VU1_MAX_SEGMENTS 20u
/* A mesh record has six header quadwords and four per vertex. */
#define TTT_VU1_MESH_MAX_VERTICES ((256u - 6u) / 4u)
#define TTT_VU1_MESH_MAX_SEGMENTS (256u / 10u + 1u)
#include <emmintrin.h>
static unsigned rd(const void* p)
{
	unsigned x;
	memcpy(&x, p, 4);
	return x;
}
static void wr(void* p, unsigned x) { memcpy(p, &x, 4); }
static float mul(float a, float b)
{
	return a * b;
}
static float add(float a, float b)
{
	return a + b;
}
static float dv(float a, float b)
{
	return a / b;
}
static void load(float* v, unsigned reg, const unsigned char* m, unsigned q) { memcpy(v + reg * 4, m + (q & 1023) * 16, 16); }
static void store(unsigned char* m, unsigned q, const float* v, unsigned reg) { memcpy(m + (q & 1023) * 16, v + reg * 4, 16); }
static float fl(const void* p)
{
	float f;
	memcpy(&f, p, 4);
	return f;
}
/* Fold columns in the original non-fused order, across both influences.
 * The scalar path is an independently compiled arithmetic reference. */
static void transform_pair(float* out, const unsigned char* memory, unsigned base0, const float* input0, unsigned count0, unsigned base1, const float* input1, unsigned count1)
{
	unsigned j;
#ifdef TTT_VU1_SCALAR
	unsigned c;
	for (c = 0; c < 4; c++)
	{
		float z = mul(fl(memory + (base0 & 1023) * 16 + c * 4), input0[0]);
		for (j = 1; j < count0; j++)
			z = add(z, mul(fl(memory + ((base0 + j) & 1023) * 16 + c * 4), input0[j]));
		for (j = 0; j < count1; j++)
			z = add(z, mul(fl(memory + ((base1 + j) & 1023) * 16 + c * 4), input1[j]));
		out[c] = z;
	}
#else
	__m128 z = _mm_mul_ps(_mm_loadu_ps((const float*)(memory + (base0 & 1023) * 16)), _mm_set1_ps(input0[0]));
	for (j = 1; j < count0; j++)
		z = _mm_add_ps(z, _mm_mul_ps(_mm_loadu_ps((const float*)(memory + ((base0 + j) & 1023) * 16)), _mm_set1_ps(input0[j])));
	for (j = 0; j < count1; j++)
		z = _mm_add_ps(z, _mm_mul_ps(_mm_loadu_ps((const float*)(memory + ((base1 + j) & 1023) * 16)), _mm_set1_ps(input1[j])));
	_mm_storeu_ps(out, z);
#endif
}
static void convert(float* v, unsigned dst, unsigned src, float scale)
{
#ifdef TTT_VU1_SCALAR
	unsigned c;
	for (c = 0; c < 4; c++)
	{
		float z = v[src * 4 + c];
		unsigned bits, result;
		if (scale != 1)
			z = mul(z, scale);
		bits = rd(&z);
		if ((bits & 0x7fffffffu) >= 0x4f000000u)
			result = bits & 0x80000000u ? 0x80000000u : 0x7fffffffu;
		else
			result = (uint32_t)(int32_t)z;
		wr(v + dst * 4 + c, result);
	}
#else
	__m128 z = _mm_loadu_ps(v + src * 4);
	__m128i mask;
	if (scale != 1)
		z = _mm_mul_ps(z, _mm_set1_ps(scale));
	mask = _mm_cmpgt_epi32(_mm_castps_si128(z), _mm_set1_epi32(0x4effffff));
	_mm_storeu_si128((__m128i*)(v + dst * 4), _mm_xor_si128(_mm_cvttps_epi32(z), mask));
#endif
}

/* prepare() has proved the complete source/output/palette bounds and every
 * denominator. The VU owner cannot change that borrowed input during this
 * call; after XGKICK there is no rejecting path and no packet rollback. */
static int batch564_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top, const float* __restrict positions)
{
	float* v = (float*)vu;
	unsigned i, j, c, n, header, p = top, d = (top + 225) & 1023, advance = 8, segments = 0, total = 0, lastn = 0, vertex = 0, last_input = 0, last_header = 0, csr = _mm_getcsr();
	float normal[4], pos[4], light[4], q = 0, oldq = fl(vu + 1120), acc[4];
	unsigned id0 = rd(vu + 512 + 10 * 16), id1 = rd(vu + 512 + 11 * 16);
	q = fl(vu + 512 + 22 * 16);
	memcpy(acc, vu + 1024, 16);
	_mm_setcsr(0xffc0);
	wr(vu + 512 + 7 * 16, (top + 228) & 65535);
	wr(vu + 512 + 18 * 16, 0);
	for (;;)
	{
		segments++;
		last_header = p;
		for (i = 0; i < 5; i++)
			memcpy(mem + ((d + 3 + i) & 1023) * 16, mem + ((p + 1 + i) & 1023) * 16, 16);
		header = rd(mem + ((p + 5) & 1023) * 16) & 65535;
		n = header & 32767;
		lastn = n;
		total += n;

		p = (p + 6) & 1023;
		if (!n)
			break;
		for (i = 0; i < n; i++)
		{
			last_input = p;
			id0 = rd(mem + p * 16 + 8) & 65535;
			id1 = rd(mem + p * 16 + 12) & 65535;
			convert(v, 20, 19, 1);
			if (v[16 * 4 + 3] <= 0)
				v[16 * 4 + 3] = 0;
			convert(v, 17, 16, 16);
			transform_pair(normal, mem, id0 + 3, (const float*)(mem + ((p + 1) & 1023) * 16), 3, id1 + 3, (const float*)(mem + ((p + 2) & 1023) * 16), 3);

			id0 = (id0 - 1) & 65535;
			id1 = (id1 - 1) & 65535;
			if (positions)
				memcpy(pos, positions + vertex * 4, 16);
			else
				transform_pair(pos, mem, id0, (const float*)(mem + ((p + 3) & 1023) * 16), 4, id1, (const float*)(mem + ((p + 4) & 1023) * 16), 4);
			vertex++;

			for (c = 0; c < 3; c++)
				if (normal[c] <= 0)
					normal[c] = 0;
			normal[3] = 1;
			store(mem, d, v, 22);
			store(mem, d + 1, v, 20);
			store(mem, d + 2, v, 17);
			memcpy(v + 22 * 4, mem + p * 16, 8);
			transform_pair(light, (const unsigned char*)v, 5, normal, 3, 0, NULL, 0);
			oldq = q;
			q = dv(v[0 * 4 + 3], pos[3]);
			p = (p + 5) & 1023;
			v[22 * 4 + 2] = mul(v[1 * 4 + 2], v[0 * 4 + 3]);
			d = (d + advance) & 1023;
			advance = 3;
			for (c = 0; c < 3; c++)
			{
				v[18 * 4 + c] = add(v[c], v[8 * 4 + c]);
				acc[c] = add(v[c], v[18 * 4 + c]);
				v[19 * 4 + c] = add(acc[c], mul(light[c], fl(vu + 512 + 21 * 16)));
			}
			v[18 * 4 + 3] = mul(v[0 * 4 + 3], v[0]);
			acc[3] = add(v[0 * 4 + 3], v[18 * 4 + 3]);
			v[19 * 4 + 3] = add(acc[3], mul(normal[3], fl(vu + 512 + 21 * 16)));
			acc[3] = add(v[6 * 4 + 3], v[0]);
			v[16 * 4 + 3] = add(acc[3], mul(v[5 * 4 + 3], pos[3]));
			for (c = 0; c < 3; c++)
			{
				v[22 * 4 + c] = mul(v[22 * 4 + c], q);
				v[16 * 4 + c] = mul(pos[c], q);
				if (v[19 * 4 + c] > v[9 * 4 + 2])
					v[19 * 4 + c] = v[9 * 4 + 2];
			}
			if (v[16 * 4 + 3] > v[9 * 4 + 2])
				v[16 * 4 + 3] = v[9 * 4 + 2];
		}
		advance = 8;
		if ((int16_t)header < 0)
			break;
	}
	if (v[16 * 4 + 3] <= 0)
		v[16 * 4 + 3] = 0;
	convert(v, 20, 19, 1);
	convert(v, 17, 16, 16);
	store(mem, d, v, 22);
	store(mem, d + 1, v, 20);
	store(mem, d + 2, v, 17);
	/* Only the final register view is architectural at completion. Keep
	 * bounded borrows to the last records rather than staging each vertex. */
	if (vertex)
	{
		for (j = 0; j < 3; j++)
		{
			load(v, 2 + j, mem, id0 + 4 + j);
			load(v, 28 + j, mem, id1 + 4 + j);
		}
		load(v, 14, mem, last_input + 3);
		load(v, 15, mem, last_input + 4);
		for (j = 0; j < 4; j++)
			load(v, 10 + j, mem, id0 + j);
		if (lastn)
			for (j = 0; j < 4; j++)
				load(v, 24 + j, mem, id1 + j);
	}
	if (!lastn)
	{
		load(v, 24, mem, last_header + 5);
		for (j = 1; j < 4; j++)
			load(v, 24 + j, mem, last_header + 1 + j);
	}
	for (c = 0; c < 4; c++)
		v[256 + c] = acc[c];
	wr(vu + 512 + 4 * 16, 8);
	wr(vu + 512 + 5 * 16, p);
	wr(vu + 512 + 6 * 16, d);
	wr(vu + 512 + 8 * 16, 0);
	wr(vu + 512 + 9 * 16, header);
	wr(vu + 512 + 10 * 16, id0);
	wr(vu + 512 + 11 * 16, id1);
	memcpy(vu + 512 + 22 * 16, &q, 4);
	wr(vu + 512 + 26 * 16, 0x5af);
	memcpy(vu + 1120, &oldq, 4);
	{
		uint64_t cyc;
		memcpy(&cyc, vu + 1080, 8);
		cyc += 39u * total + 17u * segments + 20u - (lastn ? 0u : 3u);
		memcpy(vu + 1080, &cyc, 8);
	}
	memset(vu + 1152, 0, 16);
	_mm_setcsr(csr);
	return 1;
}
/* The common mesh path borrows complete input records. Its final packets
 * are written directly to VU memory; the GIF publication keeps its existing
 * asynchronous snapshot. prepare() proves all bounds and denominators first. */
static unsigned mesh_clip(unsigned clip, const float* v, float w)
{
#ifdef TTT_VU1_SCALAR
	unsigned c;
	float b = w < 0 ? -w : w;
	clip = (clip << 6) & 0xffffff;
	for (c = 0; c < 3; c++)
	{
		if (v[c] > b)
			clip |= 1u << (2 * c);
		if (v[c] < -b)
			clip |= 2u << (2 * c);
	}
	return clip;
#else
	static const unsigned char spread[8] = {0, 1, 4, 5, 16, 17, 20, 21};
	__m128 value = _mm_loadu_ps(v);
	__m128 bound = _mm_set1_ps(w < 0 ? -w : w);
	unsigned positive = (unsigned)_mm_movemask_ps(_mm_cmpgt_ps(value, bound)) & 7u;
	unsigned negative = (unsigned)_mm_movemask_ps(_mm_cmplt_ps(value, _mm_sub_ps(_mm_setzero_ps(), bound))) & 7u;
	return ((clip << 6) | spread[positive] | ((unsigned)spread[negative] << 1)) & 0xffffffu;
#endif
}
static int batch050_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top, const float* __restrict positions)
{
	unsigned p = top, d = top + 262, base = d, segments = 0, total = 0, vertex = 0, n, header, flags, i, c, lastn = 0, clip = 0, csr;
	int cycle_adjust = 0;
	unsigned mac = 0, status = rd(vu + 1168), arch, endpc, projected_ran = 0;
	float *v = (float*)vu, normal[4], pos[4], lit[4], color[4], acc[4], screen[4], xyz[4], uv[4], q = fl(vu + 512 + 22 * 16), oldq = fl(vu + 1120);
	float delta[3], sum, reciprocal = fl(vu + 512 + 23 * 16), oldp = fl(vu + 1124), tx, tz;
	uint64_t cyc;
	csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	xyz[3] = 0;
	memcpy(acc, vu + 1024, 16);
	wr(vu + 512 + 7 * 16, base);
	for (;;)
	{
		segments++;
		flags = rd(mem + p * 16) & 65535;
		header = rd(mem + (p + 5) * 16) & 65535;
		n = header & 32767;
		lastn = n;
		total += n;
		for (i = 0; i < 3; i++)
			clip = mesh_clip(clip, v + 31 * 4, v[3]);
		load(v, 20, mem, p + 1);
		load(v, 25, mem, p + 2);
		load(v, 26, mem, p + 3);
		load(v, 19, mem, p + 4);
		load(v, 24, mem, p + 5);
		store(mem, d, v, 20);
		store(mem, d + 1, v, 25);
		store(mem, d + 2, v, 26);
		store(mem, d + 3, v, 19);
		store(mem, d + 4, v, 24);
		load(v, 14, mem, p + 9);
		load(v, 18, mem, p + 8);
		p += 6;
		if (!n)
			break;
		d += 5;
		/* Taken dispatch branches skip checks; the environment body also
		 * executes four fewer instruction pairs per vertex. */
		if (flags & 8u)
			cycle_adjust += 27 * (int)n - 32;
		else if (flags & 1u)
			cycle_adjust -= 24 + 4 * (int)n;
		else if (flags & 0x10u)
			cycle_adjust -= 20 + 5 * (int)n;
		else if (flags & 4u)
			cycle_adjust -= 16;
		else if (flags & 0x40u)
			cycle_adjust -= 4;
		else if (flags & 0x100u)
			cycle_adjust -= 5 * (int)n;
		wr(vu + 512 + 11 * 16, (flags & 8u) ? 8u : (flags & 1u) ? 1u :
											   (flags & 0x10u)  ? 0x10u :
											   (flags & 0x40u)  ? 0x40u :
																  flags & 0x100u);
		if (flags & 1u)
		{
			for (c = 0; c < 4; c++)
				color[c] = mul(v[4 + c], fl(vu + 512 + 21 * 16));
			color[3] = mul(color[3], v[8 * 4 + 3]);
			convert(color, 0, 0, 1);
		}
		if ((flags & 4u) && !(flags & 0x19u))
		{
			memcpy(uv, v + 24 * 4, 16);
			for (c = 0; c < 4; c++)
				color[c] = mul(v[4 + c], fl(vu + 512 + 21 * 16));
			convert(color, 0, 0, 1);
		}
		for (i = 0; i < n; i++)
		{
			if (flags & 8u)
			{
				for (c = 0; c < 3; c++)
					delta[c] = v[21 * 4 + c] - fl(mem + (p + 3u) * 16u + c * 4u);
				delta[1] = mul(delta[1], v[31 * 4 + 3]);
				sum = add(add(mul(delta[0], delta[0]), mul(delta[1], delta[1])), mul(delta[2], delta[2]));
				oldp = reciprocal;
				reciprocal = dv(1, _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(sum))));
				memcpy(pos, positions + vertex * 4, 16);
				vertex++;
				memcpy(v + 15 * 4, pos, 16);
				load(v, 20, mem, p);
				load(v, 18, mem, p + 2);
				v[20 * 4 + 3] = mul((float)(int32_t)rd(v + 20 * 4 + 3), v[8 * 4 + 3]);
				v[23 * 4] = add(v[0], v[3 * 4 + 3]);
				v[23 * 4 + 2] = v[0] - v[2 * 4 + 3];
				v[19 * 4] = add(v[0], v[2 * 4 + 3]);
				v[19 * 4 + 2] = add(v[0], v[3 * 4 + 3]);
				memcpy(v + 27 * 4, v + 1 * 4, 16);
				v[16 * 4 + 3] = add(add(v[6 * 4 + 3], v[0]), mul(v[5 * 4 + 3], pos[3]));
				oldq = q;
				q = dv(v[3], pos[3]);
				color[0] = v[20 * 4 + 3];
				color[1] = color[2] = color[3] = 0;
				convert(color, 0, 0, 1);
				wr(v + 20 * 4 + 3, rd(color));
				for (c = 0; c < 3; c++)
					v[16 * 4 + c] = mul(pos[c], q);
				tx = add(mul(v[23 * 4], delta[0]), mul(v[19 * 4], delta[2]));
				tz = add(mul(v[23 * 4 + 2], delta[0]), mul(v[19 * 4 + 2], delta[2]));
				for (c = 0; c < 4; c++)
				{
					acc[c] = mul(v[31 * 4 + c], v[16 * 4 + c]);
					v[17 * 4 + c] = acc[c] - mul(v[27 * 4 + c], v[3]);
				}
				v[22 * 4] = tx;
				v[22 * 4 + 1] = delta[1];
				v[22 * 4 + 2] = tz;
				if (v[16 * 4 + 3] > v[9 * 4 + 2])
					v[16 * 4 + 3] = v[9 * 4 + 2];
				acc[0] = mul(v[23 * 4], v[18 * 4]);
				acc[2] = mul(v[23 * 4 + 2], v[18 * 4]);
				clip = mesh_clip(clip, v + 17 * 4, v[1 * 4 + 3]);
				if (v[16 * 4 + 3] <= v[0])
					v[16 * 4 + 3] = v[0];
				load(v, 14, mem, p + 7);
				convert(v, 16, 16, 16);
				v[26 * 4] = reciprocal;
				for (c = 0; c < 3; c++)
					v[25 * 4 + c] = mul(v[22 * 4 + c], reciprocal);
				v[26 * 4 + 1] = mul(v[25 * 4 + 1], v[18 * 4 + 1]);
				v[26 * 4 + 2] = mul(v[25 * 4 + 2], v[18 * 4 + 2]);
				if (!(clip & 0x3ffffu))
				{
					acc[0] = add(mul(v[25 * 4], v[18 * 4]), mul(v[1 * 4], v[26 * 4 + 1]));
					v[26 * 4] = add(acc[0], mul(v[1 * 4], v[26 * 4 + 2]));
					for (c = 0; c < 3; c++)
					{
						v[18 * 4 + c] = add(v[18 * 4 + c], v[18 * 4 + c]);
						acc[c] = add(v[c] - v[25 * 4 + c], mul(v[18 * 4 + c], v[26 * 4]));
					}
					for (c = 0; c < 3; c++)
						v[26 * 4 + c] = add(acc[c], mul(v[1 * 4 + c], v[3]));
					v[24 * 4 + 2] = mul(v[1 * 4 + 2], q);
					v[26 * 4 + 3] = mul(v[9 * 4 + 3], q);
					v[26 * 4 + 1] = mul(v[1 * 4 + 1], v[26 * 4 + 2]);
				}
				else
					cycle_adjust -= 15;
				for (c = 0; c < 2; c++)
					v[24 * 4 + c] = mul(v[26 * 4 + c], v[26 * 4 + 3]);
				store(mem, d, v, 24);
				store(mem, d + 1, v, 20);
				store(mem, d + 2, v, 16);
				wr(vu + 512 + 3 * 16, d);
				wr(vu + 512 + 2 * 16, rd(v + 16 * 4 + 3) & 65535u);
				wr(vu + 512 + 1 * 16, ((clip & 0x3ffffu) ? 32768u : 0u) | (rd(v + 16 * 4 + 3) & 65535u));
				wr(mem + (d + 2u) * 16u + 12u, rd(vu + 512 + 1 * 16));
				p += 4;
				d += 3;
				continue;
			}
			if (flags & 1u)
			{
				memcpy(pos, positions + vertex * 4, 16);
				vertex++;
				transform_pair(lit, (const unsigned char*)v, 28, (const float*)(mem + (p + 2u) * 16u), 3, 0, NULL, 0);
				acc[3] = add(mul(v[28 * 4 + 3], fl(mem + (p + 2u) * 16u)), mul(v[29 * 4 + 3], fl(mem + (p + 2u) * 16u + 4u)));
				screen[3] = add(add(v[6 * 4 + 3], v[0]), mul(v[5 * 4 + 3], pos[3]));
				if (screen[3] > v[9 * 4 + 2])
					screen[3] = v[9 * 4 + 2];
				if (screen[3] <= v[0])
					screen[3] = v[0];
				oldq = q;
				q = dv(v[3], pos[3]);
				memcpy(uv, mem + (p + 1u) * 16u, 16);
				uv[2] = v[1 * 4 + 2];
				for (c = 0; c < 2; c++)
				{
					lit[c] = mul(lit[c], v[9 * 4]);
					uv[c] = add(lit[c], v[9 * 4 + 3]);
				}
				for (c = 0; c < 3; c++)
				{
					acc[c] = v[c] - v[3];
					screen[c] = mul(pos[c], q);
					xyz[c] = add(acc[c], mul(v[31 * 4 + c], screen[c]));
					uv[c] = mul(uv[c], q);
				}
				convert(screen, 0, 0, 16);
				clip = mesh_clip(clip, xyz, v[1 * 4 + 3]);
				memcpy(mem + d * 16u, uv, 16);
				memcpy(mem + (d + 1u) * 16u, color, 16);
				memcpy(mem + (d + 2u) * 16u, screen, 16);
				wr(mem + (d + 2u) * 16u + 12u, ((clip & 0x3ffffu) ? 32768u : 0u) | (rd(screen + 3) & 65535u));
				if (i + 1u == n)
				{
					memcpy(v + 15 * 4, pos, 16);
					memcpy(v + 16 * 4, screen, 16);
					memcpy(v + 17 * 4, xyz, 12);
					memcpy(v + 20 * 4, color, 16);
					memcpy(v + 24 * 4, uv, 16);
					memcpy(v + 25 * 4, lit, 16);
					load(v, 14, mem, p + 7);
					load(v, 18, mem, p + 2);
					wr(vu + 512 + 3 * 16, d);
					wr(vu + 512 + 2 * 16, rd(screen + 3) & 65535u);
					wr(vu + 512 + 1 * 16, rd(mem + (d + 2u) * 16u + 12u));
				}
				p += 4;
				d += 3;
				continue;
			}
			if (flags & 0x10u)
			{
				memcpy(pos, positions + vertex * 4, 16);
				vertex++;
				memcpy(color, mem + p * 16u, 16);
				acc[3] = add(v[6 * 4 + 3], v[0]);
				screen[3] = add(add(v[6 * 4 + 3], v[0]), mul(v[5 * 4 + 3], pos[3]));
				if (screen[3] > v[9 * 4 + 2])
					screen[3] = v[9 * 4 + 2];
				if (screen[3] <= v[0])
					screen[3] = v[0];
				oldq = q;
				q = dv(v[3], pos[3]);
				memcpy(uv, mem + (p + 1u) * 16u, 16);
				uv[2] = v[1 * 4 + 2];
				for (c = 0; c < 3; c++)
				{
					acc[c] = v[c] - v[3];
					screen[c] = mul(pos[c], q);
					xyz[c] = add(acc[c], mul(v[31 * 4 + c], screen[c]));
					uv[c] = mul(uv[c], q);
				}
				convert(screen, 0, 0, 16);
				clip = mesh_clip(clip, xyz, v[1 * 4 + 3]);
				memcpy(mem + d * 16u, uv, 16);
				memcpy(mem + (d + 1u) * 16u, color, 16);
				memcpy(mem + (d + 2u) * 16u, screen, 16);
				wr(mem + (d + 2u) * 16u + 12u, ((clip & 0x3ffffu) ? 32768u : 0u) | (rd(screen + 3) & 65535u));
				if (i + 1u == n)
				{
					memcpy(v + 15 * 4, pos, 16);
					memcpy(v + 16 * 4, screen, 16);
					memcpy(v + 17 * 4, xyz, 12);
					memcpy(v + 20 * 4, color, 16);
					memcpy(v + 24 * 4, uv, 16);
					load(v, 14, mem, p + 7);
					wr(vu + 512 + 3 * 16, d);
					wr(vu + 512 + 2 * 16, rd(screen + 3) & 65535u);
					wr(vu + 512 + 1 * 16, rd(mem + (d + 2u) * 16u + 12u));
				}
				p += 4;
				d += 3;
				continue;
			}

			/* prepare() proved that every spherical vertex takes the clipped
			 * branch. The arctangent path and its delayed flags stay on LLE. */
			if (flags & 4u)
			{
				for (c = 0; c < 3; c++)
					delta[c] = v[21 * 4 + c] - fl(mem + (p + 3u) * 16u + c * 4u);
				sum = add(add(mul(delta[0], delta[0]), mul(delta[1], delta[1])), mul(delta[2], delta[2]));
				oldp = reciprocal;
				reciprocal = dv(1, _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(sum))));
				memcpy(pos, positions + vertex++ * 4, 16);
				acc[3] = add(v[6 * 4 + 3], v[0]);
				screen[3] = add(acc[3], mul(v[5 * 4 + 3], pos[3]));
				oldq = q;
				q = dv(v[3], pos[3]);
				for (c = 0; c < 3; c++)
				{
					screen[c] = mul(pos[c], q);
					acc[c] = v[c] - v[3];
					xyz[c] = add(acc[c], mul(v[31 * 4 + c], screen[c]));
					delta[c] = mul(delta[c], reciprocal);
				}
				if (screen[3] > v[9 * 4 + 2])
					screen[3] = v[9 * 4 + 2];
				if (screen[3] <= v[0])
					screen[3] = v[0];
				clip = mesh_clip(clip, xyz, v[3]);
				convert(screen, 0, 0, 16);
				uv[2] = v[4 + 2];
				for (c = 0; c < 3; c++)
					uv[c] = mul(uv[c], q);
				memcpy(mem + d * 16u, uv, 16);
				memcpy(mem + (d + 1u) * 16u, color, 16);
				memcpy(mem + (d + 2u) * 16u, screen, 16);
				wr(mem + (d + 2u) * 16u + 12u, 32768u | (rd(screen + 3) & 65535u));
				if (i + 1u == n)
				{
					memcpy(v + 15 * 4, pos, 16);
					memcpy(v + 16 * 4, screen, 16);
					memcpy(v + 17 * 4, xyz, 12);
					memcpy(v + 20 * 4, color, 16);
					memcpy(v + 22 * 4, delta, 12);
					v[22 * 4 + 3] = reciprocal;
					memcpy(v + 24 * 4, uv, 16);
					load(v, 18, mem, p + 2);
					load(v, 14, mem, p + 7);
					for (c = 1; c < 3; c++)
						v[26 * 4 + c] = mul(v[18 * 4 + c], delta[c]);
					wr(vu + 512 + 1 * 16, 32768u | (rd(screen + 3) & 65535u));
					wr(vu + 512 + 2 * 16, rd(screen + 3) & 65535u);
					wr(vu + 512 + 3 * 16, d);
					wr(vu + 512 + 11 * 16, 0x400u);
				}
				cycle_adjust += 6;
				p += 4;
				d += 3;
				continue;
			}
			if ((flags & 0x100u) && !(flags & 0x40u))
			{
				memcpy(pos, positions + vertex * 4, 16);
				vertex++;
				memcpy(v + 15 * 4, pos, 16);
				load(v, 20, mem, p);
				load(v, 24, mem, p + 1);
				load(v, 14, mem, p + 7);
				mac = 0;
				for (c = 0; c < 4; c++)
				{
					if (rd(pos + c) & 0x80000000u)
						mac |= 128u >> c;
					if (pos[c] == 0)
						mac |= 8u >> c;
					v[22 * 4 + c] = add(v[c], v[3]);
				}
				status = (status & 0xfff000ffu) | mac | (mac << 8);
				projected_ran = 1;

				oldq = q;
				q = dv(v[3], pos[3]);
				v[19 * 4] = mul(v[0], v[0]);
				v[19 * 4 + 1] = mul(v[1], v[0]);
				v[19 * 4 + 2] = (float)(mac & 16u);
				acc[3] = add(add(mul(v[10 * 4 + 3], fl(mem + (p + 3u) * 16u)), mul(v[11 * 4 + 3], fl(mem + (p + 3u) * 16u + 4u))), mul(v[12 * 4 + 3], fl(mem + (p + 3u) * 16u + 8u)));
				for (c = 0; c < 3; c++)
				{
					v[16 * 4 + c] = mul(pos[c], q);
					v[24 * 4 + c] = mul(c == 2 ? v[1 * 4 + c] : v[24 * 4 + c], q);
					acc[c] = mul(v[31 * 4 + c], v[16 * 4 + c]) - mul(v[22 * 4 + c], v[3]);
					v[17 * 4 + c] = add(acc[c], mul(v[19 * 4 + c], v[3]));
				}
				v[16 * 4 + 2] = v[2];
				convert(v, 16, 16, 16);
				clip = mesh_clip(clip, v + 17 * 4, v[3]);
				wr(vu + 512 + 3 * 16, d);
				wr(vu + 512 + 2 * 16, mac & 16u);
				wr(vu + 512 + 1 * 16, (clip & 0x1f7dfu) ? 65535u : 0u);
				store(mem, d, v, 24);
				store(mem, d + 1, v, 20);
				store(mem, d + 2, v, 16);
				wr(mem + (d + 2u) * 16u + 12u, rd(vu + 512 + 1 * 16));
				p += 4;
				d += 3;
				continue;
			}
			transform_pair(normal, (const unsigned char*)v, 2, (const float*)(mem + (p + 2u) * 16u), 3, 0, NULL, 0);
#ifdef TTT_VU1_SCALAR
			for (c = 0; c < 4; c++)
				normal[c] = normal[c] <= v[0] ? v[0] : normal[c];
#else
			_mm_storeu_ps(normal, _mm_max_ps(_mm_loadu_ps(normal), _mm_setzero_ps()));
#endif
			memcpy(pos, positions + vertex * 4, 16);
			vertex++;
			transform_pair(lit, (const unsigned char*)v, 5, normal, 3, 0, NULL, 0);
			lit[3] = mul(v[3], v[8 * 4 + 3]);
			screen[3] = add(add(v[6 * 4 + 3], v[0]), mul(v[5 * 4 + 3], pos[3]));
			if (screen[3] > v[9 * 4 + 2])
				screen[3] = v[9 * 4 + 2];
			if (screen[3] <= v[0])
				screen[3] = v[0];
			oldq = q;
			q = dv(v[3], pos[3]);
			memcpy(uv, mem + (p + 1u) * 16u, 16);
			uv[2] = v[1 * 4 + 2];
			for (c = 0; c < 3; c++)
			{
				screen[c] = mul(pos[c], q);
				uv[c] = mul(uv[c], q);
				xyz[c] = add(v[c] - v[3], mul(v[31 * 4 + c], screen[c]));
			}
#ifdef TTT_VU1_SCALAR
			for (c = 0; c < 4; c++)
				color[c] = (float)(int32_t)rd(mem + p * 16 + c * 4);
			for (c = 0; c < 4; c++)
				acc[c] = mul(lit[c], color[c]);
			for (c = 0; c < 4; c++)
				color[c] = add(acc[c], mul(c == 3 ? v[0] : v[4 + c], v[8 * 4 + c]));
#else
			_mm_storeu_ps(color, _mm_cvtepi32_ps(_mm_loadu_si128((const __m128i*)(mem + p * 16))));
			_mm_storeu_ps(acc, _mm_mul_ps(_mm_loadu_ps(lit), _mm_loadu_ps(color)));
			_mm_storeu_ps(color, _mm_add_ps(_mm_loadu_ps(acc), _mm_mul_ps(_mm_set_ps(v[0], v[6], v[5], v[4]), _mm_loadu_ps(v + 8 * 4))));
#endif
			for (c = 0; c < 3; c++)
				if (color[c] > v[9 * 4 + 2])
					color[c] = v[9 * 4 + 2];
			convert(color, 0, 0, 1);
			convert(screen, 0, 0, 16);
			clip = mesh_clip(clip, xyz, v[1 * 4 + 3]);
			memcpy(mem + d * 16u, uv, 16);
			memcpy(mem + (d + 1u) * 16u, color, 16);
			memcpy(mem + (d + 2u) * 16u, screen, 16);
			wr(mem + (d + 2u) * 16u + 12u, ((clip & 0x3ffffu) ? 32768u : 0u) | (rd(screen + 3) & 65535u));
			/* Intermediate registers are private until this segment ends.
			 * Publish its final register view once; output was written in place. */
			if (i + 1u == n)
			{
				memcpy(v + 15 * 4, pos, 16);
				memcpy(v + 16 * 4, screen, 16);
				memcpy(v + 17 * 4, xyz, 12);
				memcpy(v + 19 * 4, normal, 16);
				memcpy(v + 20 * 4, color, 16);
				memcpy(v + 24 * 4, uv, 16);
				for (c = 0; c < 4; c++)
					v[26 * 4 + c] = c == 3 ? v[0] : v[4 + c];
				load(v, 14, mem, p + 7);
				load(v, 18, mem, p + 6);
				wr(vu + 512 + 3 * 16, d);
				wr(vu + 512 + 2 * 16, rd(screen + 3) & 65535u);
				wr(vu + 512 + 1 * 16, rd(mem + (d + 2u) * 16u + 12u));
			}
			p += 4;
			d += 3;
		}
		if (header & 32768)
			break;
	}
	/* No consumer observes intermediate flag instances during this borrow. */
	if (projected_ran)
	{
		arch = (status & 0xffff0000u) >> 14;
		arch |= (status & 0xf00u) ? 1u : 0u;
		arch |= (status & 0xf000u) ? 2u : 0u;
		arch |= (status & 0xfu) ? 64u : 0u;
		arch |= (status & 0xf0u) ? 128u : 0u;
		wr(vu + 512 + 16 * 16, arch);
		wr(vu + 512 + 17 * 16, mac);
		for (c = 0; c < 4; c++)
		{
			wr(vu + 1136 + c * 4, mac);
			wr(vu + 1168 + c * 4, status);
		}
	}

	for (c = 0; c < 4; c++)
	{
		v[256 + c] = acc[c];
		wr(vu + 1152 + c * 4, clip);
	}
	wr(vu + 512 + 5 * 16, p);
	wr(vu + 512 + 6 * 16, d);
	wr(vu + 512 + 8 * 16, 0);
	wr(vu + 512 + 9 * 16, header);
	wr(vu + 512 + 10 * 16, flags);
	wr(vu + 512 + 18 * 16, clip);
	endpc = 0xb4u;
	if (lastn)
	{
		if (flags & 8u)
			endpc = 0x16cu;
		else if (flags & 1u)
			endpc = 0x193u;
		else if (flags & 0x10u)
			endpc = 0xdau;
		else if (flags & 4u)
			endpc = 0x246u;
		else if ((flags & 0x100u) && !(flags & 0x40u))
			endpc = 0x126u;
	}
	wr(vu + 512 + 26 * 16, endpc);
	memcpy(vu + 512 + 22 * 16, &q, 4);
	memcpy(vu + 1120, &oldq, 4);
	memcpy(vu + 512 + 23 * 16, &reciprocal, 4);
	memcpy(vu + 1124, &oldp, 4);
	memcpy(&cyc, vu + 1080, 8);
	cyc += 37 * total + 57 * segments + 6 - (lastn ? 0 : 40);
	if (cycle_adjust < 0)
		cyc -= (unsigned)-cycle_adjust;
	else
		cyc += (unsigned)cycle_adjust;
	memcpy(vu + 1080, &cyc, 8);
	_mm_setcsr(csr);
	return 1;
}

static int finite_vec(const void* p)
{
#ifdef TTT_VU1_SCALAR
	unsigned c;
	const unsigned char* b = (const unsigned char*)p;
	for (c = 0; c < 4; c++)
		if ((rd(b + c * 4) & 0x7fffffffu) > 0x4e800000u)
			return 0;
	return 1;
#else
	__m128i x = _mm_and_si128(_mm_loadu_si128(p), _mm_set1_epi32(0x7fffffff));
	return !_mm_movemask_epi8(_mm_cmpgt_epi32(x, _mm_set1_epi32(0x4e800000)));
#endif
}

static int finite_bound(const unsigned char* p)
{
	unsigned a = rd(p) & 0x7fffffffu;
	return a <= 0x4e800000u;
}
/* Setup programs publish their final register view directly. The matrices
 * remain in VU memory for the following mesh or skinning batch to borrow. */
static void setup_cycles(unsigned char* vu, unsigned cycles, unsigned pc)
{
	uint64_t before;
	memcpy(&before, vu + 1080, 8);
	before += cycles;
	memcpy(vu + 1080, &before, 8);
	wr(vu + 512 + 26 * 16, pc);
}
static int batch032(unsigned char* vu, const unsigned char* mem, unsigned top)
{
	unsigned csr;
	float z;
	if (top > 1008 || !finite_bound(mem + (top + 10) * 16 + 12))
		return 0;
	csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	z = add(fl(vu + 8), fl(mem + (top + 10) * 16 + 12));
	memcpy(vu + 10 * 16, mem + top * 16, 64);
	memcpy(vu + 2 * 16, mem + (top + 4) * 16, 48);
	memcpy(vu + 5 * 16, mem + (top + 8) * 16, 64);
	memcpy(vu + 28 * 16, mem + (top + 12) * 16, 48);
	memcpy(vu + 21 * 16, mem + (top + 15) * 16, 16);
	memcpy(vu + 31 * 16 + 8, &z, 4);
	wr(vu + 512 + 5 * 16, top);
	wr(vu + 512 + 7 * 16, 0x306);
	setup_cycles(vu, 19, 0x45);
	_mm_setcsr(csr);
	return 1;
}
static void batch55a(unsigned char* vu, const unsigned char* mem)
{
	memcpy(vu + 5 * 16, mem + 126 * 16, 64);
	wr(vu + 512 + 7 * 16, 0x320);
	setup_cycles(vu, 6, 0x560);
}
/* Metadata first: input ends before output, and all matrix borrows lie
 * outside output. A 1024-bit set validates each used palette block once.
 * Prepared positions retain checked work across the publishing boundary. */
static int batch564_prepare(const unsigned char* vu, const unsigned char* mem, unsigned top, float* positions)
{
	unsigned p = top, seg = 0, total = 0, n, tag, s, out_end, id[2], i, j, c, csr = _mm_getcsr(), vertex = 0, checked[32] = {0};
	float w;
	int result = 0;
	if (top > 798)
		return 0;
	/* MAX on unused incoming fog history must not reinterpret a host NaN. */
	if ((rd(vu + 16 * 16 + 12) & 0x7F800000u) == 0x7F800000u)
		return 0;
	for (;;)
	{
		if (++seg > TTT_VU1_MAX_SEGMENTS || p + 6 > top + 225)
			return 0;
		tag = rd(mem + (p + 5) * 16) & 65535;
		n = tag & 32767;
		if (n > 128 || p + 6 + 5 * n > top + 225)
			return 0;
		total += n;
		p += 6 + 5 * n;
		if (!n || tag & 32768)
		{
			out_end = top + 225 + (seg - (n == 0)) * 5 + total * 3 + (n ? 3 : 8);
			break;
		}
	}
	if (out_end > 1023 || total > TTT_VU1_MAX_VERTICES)
		return 0;
	for (i = 5; i < 10; i++)
		if (!finite_vec(vu + i * 16))
			return 0;
	_mm_setcsr(0xffc0);
	p = top;
	for (s = 0; s < seg; s++)
	{
		tag = rd(mem + (p + 5) * 16) & 65535;
		n = tag & 32767;
		p += 6;
		for (i = 0; i < n; i++, p += 5)
		{
			id[0] = rd(mem + p * 16 + 8) & 65535;
			id[1] = rd(mem + p * 16 + 12) & 65535;
			if (!finite_bound(mem + p * 16) || !finite_bound(mem + p * 16 + 4))
				goto done;
			for (j = 1; j <= 4; j++)
				if (!finite_vec(mem + (p + j) * 16))
					goto done;
			for (j = 0; j < 2; j++)
			{
				unsigned palette_id = id[j] & 1023, bit = 1u << (palette_id & 31);
				if (checked[palette_id >> 5] & bit)
					continue;
				checked[palette_id >> 5] |= bit;
				for (c = 0; c < 7; c++)
				{
					unsigned q = (palette_id - 1 + c) & 1023;
					if (q >= top + 225 && q < out_end)
						goto done;
					if (!finite_vec(mem + q * 16))
						goto done;
				}
			}
			{
				float projected[4];
				float* prepared = positions ? positions + vertex * 4 : projected;
				transform_pair(prepared, mem, id[0] - 1, (const float*)(mem + (p + 3) * 16), 4, id[1] - 1, (const float*)(mem + (p + 4) * 16), 4);
				w = prepared[3];
				vertex++;
				if (!(w >= 0.00000095367431640625f || w <= -0.00000095367431640625f))
					goto done;
			}
		}
	}
	result = 1;
done:
	_mm_setcsr(csr);
	return result;
}

/* Flat skinning has no division: bounded input and palette values prove
 * all arithmetic finite. Validate the borrows without staging vertices. */
static int batch320_prepare(const unsigned char* vu, const unsigned char* mem, unsigned top)
{
	unsigned p = top, segments = 0, total = 0, n, tag, out_end, i, j, c, id[2], checked[32] = {0};
	if (top > 798u || !finite_bound(vu + 512u + 21u * 16u) || !finite_vec(vu + 31u * 16u))
		return 0;
	for (;;)
	{
		if (++segments > TTT_VU1_MAX_SEGMENTS || p + 6u > top + 225u)
			return 0;
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		if (n > TTT_VU1_MAX_VERTICES || p + 6u + 5u * n > top + 225u)
			return 0;
		total += n;
		p += 6u + 5u * n;
		if (!n || (tag & 32768u))
			break;
	}
	out_end = top + 225u + (segments - (n == 0)) * 5u + total * 3u + (n ? 3u : 8u);
	if (total > TTT_VU1_MAX_VERTICES || out_end > 1024u)
		return 0;
	p = top;
	for (i = 0; i < segments; i++)
	{
		n = rd(mem + (p + 5u) * 16u) & 32767u;
		p += 6u;
		for (j = 0; j < n; j++, p += 5u)
		{
			if (!finite_vec(mem + (p + 3u) * 16u) || !finite_vec(mem + (p + 4u) * 16u))
				return 0;
			id[0] = rd(mem + p * 16u + 8u) & 65535u;
			id[1] = rd(mem + p * 16u + 12u) & 65535u;
			for (c = 0; c < 2; c++)
			{
				unsigned palette = id[c] & 1023u, row, bit = 1u << (palette & 31u);
				if (checked[palette >> 5] & bit)
					continue;
				checked[palette >> 5] |= bit;
				for (row = 0; row < 4; row++)
				{
					unsigned q = (palette - 1u + row) & 1023u;
					if ((q >= top + 225u && q < out_end) || !finite_vec(mem + q * 16u))
						return 0;
				}
			}
		}
	}
	return 1;
}
static int batch320_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top)
{
	float* v = (float*)vu;
	float current[4], acc[4];
	unsigned p = top, d = top + 225u, advance = 8, total = 0, segments = 0, n, tag, i, c, lastn, id[2], clip = rd(vu + 512 + 18 * 16), csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	memcpy(current, vu + 16 * 16, 16);
	memcpy(acc, vu + 1024, 16);
	wr(vu + 512 + 7 * 16, top + 228u);
	for (;;)
	{
		segments++;
		for (c = 0; c < 3; c++)
			clip = mesh_clip(clip, v + 31 * 4, v[3]);
		for (c = 0; c < 4; c++)
			v[20 * 4 + c] = mul(v[1 * 4 + c], fl(vu + 512 + 21 * 16));
		convert(v, 20, 20, 1);
		for (c = 0; c < 4; c++)
		{
			load(v, 24 + c, mem, p + 1u + c);
			store(mem, d + 3u + c, v, 24 + c);
		}
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		lastn = n;
		total += n;
		load(v, 24, mem, p + 5u);
		store(mem, d + 7u, v, 24);
		p += 6u;
		for (i = 0; i < n; i++)
		{
			/* The first write is the previous vertex; VI7 skips the prefix. */
			convert(current, 0, 0, 16);
			memcpy(mem + (d + 2u) * 16u, current, 16);
			store(mem, d, v, 0);
			store(mem, d + 1u, v, 20);
			id[0] = rd(mem + p * 16u + 8u) & 65535u;
			id[1] = rd(mem + p * 16u + 12u) & 65535u;
			/* The final MADDw writes the position, leaving this partial in ACC. */
			transform_pair(acc, mem, id[0] - 1u, (const float*)(mem + (p + 3u) * 16u), 4, id[1] - 1u, (const float*)(mem + (p + 4u) * 16u), 3);
			for (c = 0; c < 4; c++)
				current[c] = add(acc[c], mul(fl(mem + ((id[1] + 2u) & 1023u) * 16u + c * 4u), fl(mem + (p + 4u) * 16u + 12u)));
			if (i + 1u == n)
			{
				load(v, 14, mem, p + 3u);
				load(v, 15, mem, p + 4u);
				for (c = 0; c < 4; c++)
				{
					load(v, 10 + c, mem, id[0] - 1u + c);
					load(v, 24 + c, mem, id[1] - 1u + c);
				}
				wr(vu + 512 + 10 * 16, (id[0] - 1u) & 65535u);
				wr(vu + 512 + 11 * 16, (id[1] - 1u) & 65535u);
			}
			p += 5u;
			d += advance;
			advance = 3;
		}
		advance = 8;
		if (!n || (tag & 32768u))
			break;
	}
	convert(current, 0, 0, 16);
	memcpy(vu + 16 * 16, current, 16);
	memcpy(mem + (d + 2u) * 16u, current, 16);
	store(mem, d, v, 0);
	store(mem, d + 1u, v, 20);
	memcpy(vu + 1024, acc, 16);
	wr(vu + 512 + 4 * 16, 8);
	wr(vu + 512 + 5 * 16, p);
	wr(vu + 512 + 6 * 16, d);
	wr(vu + 512 + 8 * 16, 0);
	wr(vu + 512 + 9 * 16, tag);
	wr(vu + 512 + 18 * 16, clip);
	for (c = 0; c < 4; c++)
		wr(vu + 1152 + c * 4, clip);
	setup_cycles(vu, 20u * total + 18u * segments + 12u - (lastn ? 0u : 2u), 0x352u);
	_mm_setcsr(csr);
	return 1;
}

/* Validate the full input/output borrow and retain the projections needed
 * to prove every reciprocal safe before any previous packet is published. */
static int batch3a2_prepare(const unsigned char* vu, const unsigned char* mem, unsigned top, float* positions)
{
	unsigned p = top, d = top + 256u, segments = 0, total = 0, n, tag, i, j, c, vertex = 0, step2 = 8, step3 = 3, advance, out_end = 0, csr;
	float input[4], w;
	int result = 0;
	if (top > 768u || !finite_bound(vu + 512u + 21u * 16u))
		return 0;
	for (;;)
	{
		if (++segments > TTT_VU1_MESH_MAX_SEGMENTS || p + 10u > 1024u || p + 6u > top + 256u)
			return 0;
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		if (n > TTT_VU1_MESH_MAX_VERTICES || p + 6u + 4u * n > top + 256u)
			return 0;
		if (d + 11u > out_end)
			out_end = d + 11u;
		total += n;
		for (i = 0; i < n; i++)
		{
			if (d + 3u > out_end)
				out_end = d + 3u;
			advance = step3;
			step3 = step2;
			step2 = 3;
			d += advance;
		}
		step2 = 8;
		p += 6u + 4u * n;
		if (!n || (tag & 32768u))
			break;
	}
	if (total > TTT_VU1_MESH_MAX_VERTICES || out_end > 1024u || d + step3 + 3u > 1024u || p + 4u > 1024u)
		return 0;
	for (i = 10; i < 14; i++)
		if (!finite_vec(vu + i * 16u))
			return 0;
	for (i = 28; i < 32; i++)
		if (!finite_vec(vu + i * 16u))
			return 0;
	if (!finite_vec(vu + 16 * 16) || !finite_vec(vu + 18 * 16) || !finite_vec(vu + 21 * 16) || !finite_vec(vu + 25 * 16))
		return 0;
	csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	p = top;
	for (j = 0; j < segments; j++)
	{
		n = rd(mem + (p + 5u) * 16u) & 32767u;
		p += 6u;
		for (i = 0; i < n; i++, p += 4u)
		{
			for (c = 0; c < 3; c++)
			{
				if (!finite_bound(mem + (p + 3u) * 16u + c * 4u))
					goto done;
				input[c] = fl(mem + (p + 3u) * 16u + c * 4u);
			}
			input[3] = 1;
			transform_pair(positions + vertex * 4u, vu, 10, input, 4, 0, NULL, 0);
			w = positions[vertex * 4u + 3u];
			if (!(w >= 0.00000095367431640625f || w <= -0.00000095367431640625f))
				goto done;
			vertex++;
		}
	}
	result = 1;
done:
	_mm_setcsr(csr);
	return result;
}
static int batch3a2_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top, const float* __restrict positions)
{
	const float* v = (const float*)vu;
	float current[4], fixed[4], clipvec[4], raw_uv[4], uv[4], previous_uv[4], position[4], prefetch[4], offset[4], colour[4], acc[4], texture[4];
	float q = fl(vu + 512 + 22 * 16), oldq = fl(vu + 1120);
	unsigned p = top, d = top + 256u, segments = 0, total = 0, vertex = 0, n, tag, i, c, lastn, last_header = top, step2 = 8, step3 = 3, advance = rd(vu + 512 + 4 * 16), clip = 0, adc, masked = rd(vu + 512 + 11 * 16), csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	memcpy(current, vu + 16 * 16, 16);
	memcpy(fixed, vu + 17 * 16, 16);
	memcpy(clipvec, vu + 18 * 16, 16);
	memcpy(uv, vu + 25 * 16, 16);
	memcpy(previous_uv, vu + 26 * 16, 16);
	memcpy(position, vu + 15 * 16, 16);
	memcpy(colour, vu + 20 * 16, 16);
	for (c = 0; c < 4; c++)
		offset[c] = add(v[c], v[3]);
	for (;;)
	{
		segments++;
		last_header = p;
		/* Header input is disjoint from all output and stays immutable. */
		memcpy(mem + (d + 6u) * 16u, mem + (p + 1u) * 16u, 5u * 16u);
		colour[3] = mul(v[1 * 4 + 3], fl(vu + 512 + 21 * 16));
		convert(colour, 0, 0, 1);
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		lastn = n;
		total += n;
		memcpy(raw_uv, mem + (p + 5u) * 16u, 16);
		memcpy(prefetch, mem + (p + 9u) * 16u, 16);
		p += 6u;
		for (i = 0; i < n; i++)
		{
			advance = step3;
			step3 = step2;
			step2 = 3;
			memcpy(position, positions + vertex * 4u, 16);
			vertex++;
			clip = mesh_clip(clip, clipvec, v[3]);
			memcpy(mem + (d + 2u) * 16u, fixed, 16);
			memcpy(mem + d * 16u, previous_uv, 16);
			memcpy(mem + (d + 1u) * 16u, colour, 16);
			raw_uv[2] = mul(v[1 * 4 + 2], v[3]);
			transform_pair(texture, vu, 28, (const float*)(mem + (p + 3u) * 16u), 3, 0, NULL, 0);
			oldq = q;
			q = dv(v[3], position[3]);
			for (c = 0; c < 2; c++)
				raw_uv[c] = add(texture[c], mul(v[21 * 4 + c], v[3]));
			adc = (clip & 0x3ffffu) ? 65535u : 0u;
			masked = adc & rd(vu + 512 + 13 * 16);
			for (c = 0; c < 4; c++)
			{
				acc[c] = mul(v[31 * 4 + c], current[c]);
				clipvec[c] = acc[c] - mul(offset[c], v[1 * 4 + 3]);
			}
			/* The unused final prefetch can alias a written prefix. Capture
			 * it here, before the final two output vertices are flushed. */
			if (i + 1u == n)
				memcpy(prefetch, mem + (p + 7u) * 16u, 16);
			memcpy(fixed, current, 16);
			convert(fixed, 0, 0, 16);
#ifdef TTT_VU1_SCALAR
			for (c = 0; c < 4; c++)
				previous_uv[c] = mul(uv[c], v[3]);
#else
			_mm_storeu_ps(previous_uv, _mm_mul_ps(_mm_loadu_ps(uv), _mm_set1_ps(v[3])));
#endif
			wr(mem + (d + 2u) * 16u + 12u, masked);
			for (c = 0; c < 3; c++)
			{
				current[c] = mul(position[c], q);
				uv[c] = mul(raw_uv[c], q);
			}
			p += 4u;
			d += advance;
		}
		step2 = 8;
		if (!n || (tag & 32768u))
			break;
	}
	/* Two vertices remain in flight when the guest reaches its end bit. */
	clip = mesh_clip(clip, clipvec, v[3]);
	memcpy(mem + (d + 2u) * 16u, fixed, 16);
	memcpy(mem + d * 16u, previous_uv, 16);
	memcpy(mem + (d + 1u) * 16u, colour, 16);
	for (c = 0; c < 4; c++)
	{
		acc[c] = mul(v[31 * 4 + c], current[c]);
		clipvec[c] = acc[c] - mul(offset[c], v[1 * 4 + 3]);
	}
	memcpy(fixed, current, 16);
	convert(fixed, 0, 0, 16);
	wr(mem + (d + 2u) * 16u + 12u, (clip & 0x3ffffu) ? 65535u : 0u);
	clip = mesh_clip(clip, clipvec, v[3]);
	d += step3;
	memcpy(mem + (d + 2u) * 16u, fixed, 16);
	memcpy(mem + d * 16u, uv, 16);
	memcpy(mem + (d + 1u) * 16u, colour, 16);
	adc = (clip & 0x3ffffu) ? 65535u : 0u;
	wr(mem + (d + 2u) * 16u + 12u, adc);
	/* Only this owner can observe the register bank during the batch. */
	memcpy(vu + 14 * 16, prefetch, 16);
	memcpy(vu + 15 * 16, position, 16);
	memcpy(vu + 16 * 16, current, 16);
	memcpy(vu + 17 * 16, fixed, 16);
	memcpy(vu + 18 * 16, clipvec, 16);
	memcpy(vu + 19 * 16, mem + (last_header + 4u) * 16u, 16);
	memcpy(vu + 20 * 16, colour, 16);
	memcpy(vu + 23 * 16, mem + (last_header + 3u) * 16u, 16);
	memcpy(vu + 24 * 16, raw_uv, 16);
	memcpy(vu + 25 * 16, uv, 16);
	memcpy(vu + 26 * 16, previous_uv, 16);
	memcpy(vu + 27 * 16, offset, 16);
	memcpy(vu + 1024, acc, 16);
	wr(vu + 512 + 1 * 16, adc);
	wr(vu + 512 + 2 * 16, step2);
	wr(vu + 512 + 3 * 16, step3);
	wr(vu + 512 + 4 * 16, advance);
	wr(vu + 512 + 5 * 16, p);
	wr(vu + 512 + 6 * 16, d);
	wr(vu + 512 + 7 * 16, top + 262u);
	wr(vu + 512 + 8 * 16, 0);
	wr(vu + 512 + 9 * 16, tag);
	wr(vu + 512 + 11 * 16, masked);
	wr(vu + 512 + 18 * 16, clip);
	for (c = 0; c < 4; c++)
		wr(vu + 1152 + c * 4, clip);
	memcpy(vu + 512 + 22 * 16, &q, 4);
	memcpy(vu + 1120, &oldq, 4);
	setup_cycles(vu, 16u * total + 17u * segments + 23u - (lastn ? 0u : 2u), 0x3a2u);
	_mm_setcsr(csr);
	return 1;
}

/* At most 256 input quadwords, disjoint from output at top + 262.
 * Keep validated projections to avoid doing their matrix multiply twice.
 * No VU state or output is changed before the complete batch is accepted.
 * Return validity plus signature bits: 2 environment, 4 reflection, 8 projected, 16 unlit, 32 clipped spherical. */
static int batch050_prepare(const unsigned char* vu, const unsigned char* mem, unsigned top, float* positions)
{
	unsigned p = top, segments = 0, total = 0, n, header, flags, i, j, c, vertex = 0, environment = 0, reflection = 0, projected = 0, unlit = 0, spherical = 0;
	unsigned csr;
	float input[4], w, delta[3], length, xyz[4], q;
	unsigned clip = 0;
	int result = 0;
	if (top > 768u)
		return 0;
	for (;;)
	{
		if (++segments > TTT_VU1_MESH_MAX_SEGMENTS || p + 10u > 1024u || p + 6u > top + 256u)
			return 0;
		flags = rd(mem + p * 16u) & 65535u;
		header = rd(mem + (p + 5u) * 16u) & 65535u;
		n = header & 32767u;
		if ((flags & ~0x3ddu) || n > TTT_VU1_MESH_MAX_VERTICES || p + 6u + 4u * n > top + 256u)
			return 0;
		/* The clipped branch still multiplies UV by this carried scale. */
		if (n && (flags & 8u) && !finite_bound(mem + (p + 3u) * 16u + 12u))
			return 0;
		total += n;
		if (n && (flags & 0x100u) && !(flags & 0x5du))
			projected = 1;
		if (n && (flags & 0x10u) && !(flags & 9u))
			unlit = 1;
		if (n && (flags & 4u) && !(flags & 0x19u))
		{
			spherical = 1;
			if (!finite_bound(mem + (p + 5u) * 16u) || !finite_bound(mem + (p + 5u) * 16u + 4u))
				return 0;
		}
		if (n && (flags & 8u))
			reflection = 1;
		if (n && (flags & 1u))
			environment = 1;
		p += 6u + 4u * n;
		if (!n || (header & 32768u))
			break;
	}
	if (total > TTT_VU1_MESH_MAX_VERTICES || top + 262u + segments * 5u + total * 3u > 1024u)
		return 0;
	/* With no vertex, only three header CLIPs run. Preserve the general
  * recompiler for an incoming history not covered by the empty fast path. */
	if (!total && rd(vu + 512u + 18u * 16u))
		return 0;
	for (i = 2; i < 14; i++)
		if (!finite_vec(vu + i * 16u))
			return 0;
	if (!finite_vec(vu + 31u * 16u))
		return 0;
	if (projected)
	{
		/* Sticky flags can include earlier pipeline intermediates. Keep
		 * unsaturated startup histories on the original flag machinery. */
		if ((rd(vu + 1168) & 255u) != 255u || !finite_bound(vu + 16u * 16u + 12u))
			return 0;
		for (i = 1; i < 4; i++)
			if (rd(vu + 1168 + i * 4u) != rd(vu + 1168) || rd(vu + 1136 + i * 4u) != rd(vu + 1136))
				return 0;
	}
	if ((reflection || spherical) && !finite_vec(vu + 21u * 16u))
		return 0;
	if (environment)
	{
		for (i = 28; i < 31; i++)
			if (!finite_vec(vu + i * 16u))
				return 0;
		if (!finite_bound(vu + 512u + 21u * 16u))
			return 0;
	}
	if (spherical && !finite_bound(vu + 512u + 21u * 16u))
		return 0;
	if (spherical && projected)
		return 0;
	csr = _mm_getcsr();
	_mm_setcsr(0xffc0);
	p = top;
	for (j = 0; j < segments; j++)
	{
		flags = rd(mem + p * 16u) & 65535u;
		n = rd(mem + (p + 5u) * 16u) & 32767u;
		if (spherical)
			for (i = 0; i < 3; i++)
				clip = mesh_clip(clip, (const float*)(vu + 31u * 16u), fl(vu + 12u));
		p += 6u;
		for (i = 0; i < n; i++, p += 4u)
		{
			if (!finite_vec(mem + (p + 1u) * 16u) || !finite_vec(mem + (p + 2u) * 16u))
				goto done;
			for (c = 0; c < 3; c++)
			{
				if (!finite_bound(mem + (p + 3u) * 16u + c * 4u))
					goto done;
				input[c] = fl(mem + (p + 3u) * 16u + c * 4u);
			}
			if ((flags & 8u) || ((flags & 4u) && !(flags & 0x19u)))
			{
				/* Normals <= 2^20 keep reflected UV products finite even
				 * at the other 2^30 input bounds. Bound the reciprocal too. */
				for (c = 0; c < 3; c++)
				{
					delta[c] = fl(vu + 21u * 16u + c * 4u) - input[c];
					if ((rd(mem + (p + 2u) * 16u + c * 4u) & 0x7fffffffu) > 0x49800000u)
						goto done;
				}
				if (flags & 8u)
					delta[1] = mul(delta[1], fl(vu + 31u * 16u + 12u));
				length = add(add(mul(delta[0], delta[0]), mul(delta[1], delta[1])), mul(delta[2], delta[2]));
				if (!(length >= 0.0000000000009094947017729282379150390625f))
					goto done;
			}
			input[3] = 1;
			transform_pair(positions + vertex * 4u, vu, 10, input, 4, 0, NULL, 0);
			w = positions[vertex * 4u + 3u];
			if (!(w >= 0.00000095367431640625f || w <= -0.00000095367431640625f))
				goto done;
			if (spherical)
			{
				/* Carried UV is repeatedly scaled; |Q| <= 1 bounds the product.
				 * Reject before publication if any spherical vertex is visible. */
				if ((flags & 4u) && !(flags & 0x19u) && !(w >= 1 || w <= -1))
					goto done;
				q = dv(fl(vu + 12u), w);
				for (c = 0; c < 3; c++)
					xyz[c] = add(fl(vu + c * 4u) - fl(vu + 12u), mul(fl(vu + 31u * 16u + c * 4u), mul(positions[vertex * 4u + c], q)));
				clip = mesh_clip(clip, xyz, fl(vu + 12u));
				if ((flags & 4u) && !(flags & 0x19u) && !(clip & 0x3ffffu))
					goto done;
			}
			vertex++;
		}
	}
	result = 1 | (environment ? 2 : 0) | (reflection ? 4 : 0) | (projected ? 8 : 0) | (unlit ? 16 : 0) | (spherical ? 32 : 0);
done:
	_mm_setcsr(csr);
	return result;
}


#endif /* TTT_VU1_NATIVE */

#ifndef TTT_VU1_TEST
#include "../../pcsx2/Common.h"
#include "../../pcsx2/Config.h"
#include "../../pcsx2/VUmicro.h"
#include "../../pcsx2/MTVU.h"
#ifdef TTT_VU1_NATIVE
#define XXH_INLINE_ALL
#include "xxhash.h"
/* These adapters preserve the recompiler's packet and completion paths. */
extern void mVU_XGKICK_(u32 address);
extern void lrps2_vu1_native_complete(u32 used_cycles);
extern int lrps2_vu1_native_ready(void);
typedef char vu1_layout_check[(sizeof(VURegs) == 1680 && offsetof(VURegs, VF) == 0 &&
								  offsetof(VURegs, VI) == 512 && offsetof(VURegs, ACC) == 1024 && offsetof(VURegs, cycle) == 1080 &&
								  offsetof(VURegs, pending_q) == 1120 && offsetof(VURegs, micro_clipflags) == 1152) ?
								  1 :
								  -1];
static int native_enabled;
static int try_native(u32 cycles)
{
	unsigned top, i, csr, pc;
	u64 before;
	float positions[TTT_VU1_MESH_MAX_VERTICES][4];
	VURegs* vu = &vuRegs[1];
	pc = vu->VI[REG_TPC].UL;
	if (!native_enabled || (pc != 0x32u && pc != 0x50u && pc != 0x320u && pc != 0x3a2u && pc != 0x55au && pc != 0x564u) || cycles != vu1RunCycles ||
		!EmuConfig.Speedhacks.vuFlagHack || CHECK_XGKICKHACK || CHECK_VU_EXACTMUL || CHECK_VU_ACC_ADDSUB || CHECK_VU_EXACTDIV ||
		(EmuConfig.Cpu.VU1FPCR.bitmask & 0xFFFFu) != 0xFFC0u || !vu->Mem || !vu->Micro)
		return 0;
	if (!THREAD_VU1 && !(vuRegs[0].VI[REG_VPU_STAT].UL & 0x100u))
		return 0;
	if ((pc == 0x320u || pc == 0x3a2u) && (vu->VI[12].UL & 65535u) != 32767u)
		return 0;
	if (pc == 0x564u && rd(&vu->VI[REG_I].UL) != 0x43000000u)
		return 0;
	for (i = 0; i < 4; i++)
		if (vu->VF[0].UL[i] != (i == 3 ? 0x3F800000u : 0u) || ((pc == 0x50u || pc == 0x320u || pc == 0x3a2u || pc == 0x564u) && vu->VF[1].UL[i] != 0x3F800000u))
			return 0;
	if ((pc == 0x32u && XXH64(vu->Micro + 0x190u, 19u * 8u, 0) != 0x8300432DD6672492ULL) ||
		(pc == 0x50u && XXH64(vu->Micro + 0x280u, 102u * 8u, 0) != 0xB24F701299A0C875ULL) ||
		(pc == 0x320u && XXH64(vu->Micro + 0x1900u, 52u * 8u, 0) != 0xA7334FA514B2DC55ULL) ||
		(pc == 0x3a2u && XXH64(vu->Micro + 0x1D10u, 56u * 8u, 0) != 0xECB42746D24C29A7ULL) ||
		(pc == 0x55au && XXH64(vu->Micro + 0x2AD0u, 6u * 8u, 0) != 0x844492542A0C6ABBULL) ||
		(pc == 0x564u && XXH64(vu->Micro + 0x2B20u, 77u * 8u, 0) != 0x40A025010DBEF192ULL))
		return 0;
	if (!lrps2_vu1_native_ready())
		return 0;
	top = THREAD_VU1 ? vu1Thread.vifRegs.top : vif1Regs.top;
	/* Validate every borrow and division before XGKICK publishes anything.
  * Prepared projected positions avoid recomputing that validated work. */
	if (pc == 0x320u && !batch320_prepare((const unsigned char*)vu, vu->Mem, top))
		return 0;
	if (pc == 0x3a2u && !batch3a2_prepare((const unsigned char*)vu, vu->Mem, top, &positions[0][0]))
		return 0;
	if (pc == 0x564u && !batch564_prepare((const unsigned char*)vu, vu->Mem, top, &positions[0][0]))
		return 0;
	if (pc == 0x50u)
	{
		i = batch050_prepare((const unsigned char*)vu, vu->Mem, top, &positions[0][0]);
		if (!i || ((i & 2u) && XXH64(vu->Micro + 0xB70u, 39u * 8u, 0) != 0x2A59A89626E23AE1ULL) ||
			((i & 4u) && XXH64(vu->Micro + 0x940u, 70u * 8u, 0) != 0xF91BCA4AAF2B5E19ULL) ||
			((i & 8u) && XXH64(vu->Micro + 0x810u, 38u * 8u, 0) != 0xEA194F179F12303DULL) ||
			((i & 16u) && XXH64(vu->Micro + 0x5B0u, 36u * 8u, 0) != 0x483B0C4890E824DDULL) ||
			((i & 32u) && XXH64(vu->Micro + 0xDE0u, 138u * 8u, 0) != 0xFD46E593FF79CEFFULL))
			return 0;
	}
	before = vu->cycle;
	csr = _mm_getcsr();
	_mm_setcsr(EmuConfig.Cpu.VU1FPCR.bitmask);
	if (pc == 0x320u)
	{
		mVU_XGKICK_(vu->VI[7].UL);
		(void)batch320_prepared((unsigned char*)vu, vu->Mem, top);
	}
	else if (pc == 0x3a2u)
	{
		mVU_XGKICK_(vu->VI[7].UL);
		(void)batch3a2_prepared((unsigned char*)vu, vu->Mem, top, &positions[0][0]);
	}
	else if (pc == 0x50u)
	{
		mVU_XGKICK_(vu->VI[7].UL);
		(void)batch050_prepared((unsigned char*)vu, vu->Mem, top, &positions[0][0]);
	}
	else if (pc == 0x564u)
	{
		mVU_XGKICK_(vu->VI[7].UL);
		(void)batch564_prepared((unsigned char*)vu, vu->Mem, top, &positions[0][0]);
	}
	else if (pc == 0x32u)
	{
		if (!batch032((unsigned char*)vu, vu->Mem, top))
		{
			_mm_setcsr(csr);
			return 0;
		}
	}
	else
		batch55a((unsigned char*)vu, vu->Mem);
	lrps2_vu1_native_complete((u32)(vu->cycle - before));
	_mm_setcsr(csr);
	return 1;
}
static void native_shutdown(void) { vucpu_rec_vu1.Shutdown(); }
static void native_reset(void) { vucpu_rec_vu1.Reset(); }
static void native_start(u32 pc) { vucpu_rec_vu1.SetStartPC(pc); }
static void native_execute(u32 cycles)
{
	VURegs* vu = &vuRegs[1];
	unsigned top, n, pc = vu->VI[REG_TPC].UL;
	/* Most mesh calls are empty or use specialized programs. Keep their
	 * fallback outside the prepared kernel's larger stack frame. */
	if (pc == 0x50u || pc == 0x3a2u)
	{
		top = THREAD_VU1 ? vu1Thread.vifRegs.top : vif1Regs.top;
		if (!vu->Mem || top > 768u)
		{
			vucpu_rec_vu1.Execute(cycles);
			return;
		}
		n = rd(vu->Mem + (top + 5u) * 16u) & 32767u;
		if ((pc == 0x50u && (rd(vu->Mem + top * 16u) & ~0x3ddu & 65535u)) || !n || n > TTT_VU1_MESH_MAX_VERTICES)
		{
			vucpu_rec_vu1.Execute(cycles);
			return;
		}
	}
	if (!try_native(cycles))
		vucpu_rec_vu1.Execute(cycles);
}
static void native_clear(u32 a, u32 n) { vucpu_rec_vu1.Clear(a, n); }
static void native_resume(void) { vucpu_rec_vu1.ResumeXGkick(); }
static const struct VUmicroCpu native_provider = {1, 0, native_shutdown, native_reset, native_start, native_execute, native_clear, native_resume};
void lrps2_ttt_vu1_rebind(void)
{
	if (native_enabled && CpuVU1 == &vucpu_rec_vu1)
	{
		mtvu_wait_vu();
		CpuVU1 = &native_provider;
	}
}
void lrps2_ttt_vu1_configure(int enabled)
{
	enabled = !!enabled;
	if (native_enabled == enabled && (!enabled || CpuVU1 == &native_provider))
		return;
	if (CpuVU1 == &native_provider)
	{
		mtvu_wait_vu();
		CpuVU1 = &vucpu_rec_vu1;
	}
	native_enabled = enabled;
	lrps2_ttt_vu1_rebind();
}
#else
void lrps2_ttt_vu1_configure(int enabled) { (void)enabled; }
void lrps2_ttt_vu1_rebind(void) {}
#endif
#endif /* TTT_VU1_TEST */
