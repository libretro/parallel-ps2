#define TTT_VU1_TEST
#include "../../patch_manager/ttt/native_vu1.c"
#include <assert.h>
#include <stdio.h>
#ifdef TTT_VU1_NATIVE
static ttt_fp_state test_rounding(ttt_fp_state saved, unsigned mode)
{
#ifdef TTT_VU1_NEON
	unsigned arm_mode = mode == 1 ? 2 : (mode == 2 ? 1 : mode);
	return (saved & ~((uint64_t)3u << 22)) | ((uint64_t)arm_mode << 22) | ((uint64_t)0x08000010u << 32);
#else
	return (saved & ~0x6000u) | (mode << 13) | 0x20u;
#endif
}
static unsigned char vu[1680], memory[16384], before_vu[1680], before_memory[16384];
static float positions[44][4];
static void setf(void* p, float x) { memcpy(p, &x, 4); }
static void setup(unsigned count)
{
	unsigned i, j, base, p;
	memset(vu, 0, sizeof(vu));
	memset(memory, 0, sizeof(memory));
	setf(vu + 12, 1);
	for (i = 0; i < 4; i++)
		setf(vu + 16 + i * 4, 1);
	for (i = 0; i < 3; i++)
	{
		setf(vu + (5 + i) * 16 + i * 4, 1);
		setf(vu + 8 * 16 + i * 4, 16);
	}
	setf(vu + 5 * 16 + 12, -.5f);
	setf(vu + 6 * 16 + 12, 255);
	setf(vu + 9 * 16 + 8, 255);
	for (j = 0; j < 2; j++)
	{
		base = j ? 15 : 0;
		for (i = 0; i < 4; i++)
			setf(memory + (base + i) * 16 + i * 4, 1);
		for (i = 0; i < 3; i++)
			setf(memory + (base + 4 + i) * 16 + i * 4, 1);
	}
	wr(vu + 512 + 12 * 16, 32767);
	wr(vu + 512 + 21 * 16, 0x43000000u);
	setf(vu + 512 + 22 * 16, 1);
	for (i = 0; i < 4; i++)
	{
		setf(vu + 19 * 16 + i * 4, (float)(8 + i));
		setf(vu + 16 * 16 + i * 4, (float)(1 + i));
	}
	setf(vu + 22 * 16, .5f);
	setf(vu + 22 * 16 + 4, .25f);
	setf(vu + 22 * 16 + 8, 1);
	setf(vu + 22 * 16 + 12, 2);
	for (i = 0; i < 5; i++)
	{
		wr(memory + (126 + 1 + i) * 16, 0x100u + i);
		wr(memory + (126 + 1 + i) * 16 + 4, 0x200u + i);
	}
	wr(memory + (126 + 5) * 16, 0x8000u | count);
	for (i = 0; i < count && i < 32; i++)
	{
		p = 126 + 6 + i * 5;
		setf(memory + p * 16, .5f);
		setf(memory + p * 16 + 4, .25f);
		wr(memory + p * 16 + 8, 1);
		wr(memory + p * 16 + 12, 16);
		for (j = 1; j <= 2; j++)
		{
			setf(memory + (p + j) * 16, .125f);
			setf(memory + (p + j) * 16 + 4, .25f);
			setf(memory + (p + j) * 16 + 8, .5f);
		}
		for (j = 3; j <= 4; j++)
		{
			setf(memory + (p + j) * 16, 32 + (float)i * 2);
			setf(memory + (p + j) * 16 + 4, 64);
			setf(memory + (p + j) * 16 + 8, 128);
			setf(memory + (p + j) * 16 + 12, .5f);
		}
	}
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
}
static void packet(void)
{
	unsigned i, p;
	ttt_fp_state csr = ttt_fp_get();
	uint64_t cycles;
	setup(2);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	assert(ttt_fp_get() == csr);
	for (i = 0; i < 2; i++)
	{
		p = (126 + 233 + i * 3) * 16;
		assert(fl(memory + p) == .5f && fl(memory + p + 4) == .25f && fl(memory + p + 8) == 1 && fl(memory + p + 12) == 2);
		assert(rd(memory + p + 16) == 48 && rd(memory + p + 20) == 80 && rd(memory + p + 24) == 144 && rd(memory + p + 28) == 129);
		assert(rd(memory + p + 32) == 1024 + i * 64 && rd(memory + p + 36) == 2048 && rd(memory + p + 40) == 4096 && rd(memory + p + 44) == 4072);
	}
	assert(rd(vu + 512 + 5 * 16) == 142 && rd(vu + 512 + 6 * 16) == 362 && rd(vu + 512 + 7 * 16) == 354 && rd(vu + 512 + 26 * 16) == 0x5af);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 115);
	assert(fl(vu + 1120) == 1 && fl(vu + 1024) == 16 && fl(vu + 1036) == 255);
	assert(!memcmp(memory, before_memory, (126 + 225) * 16));
	assert(!memcmp(memory + 365 * 16, before_memory + 365 * 16, sizeof(memory) - 365 * 16));
}
static void flat_packet(void)
{
	unsigned i, p;
	ttt_fp_state saved = ttt_fp_get();
	uint64_t cycles;
	setup(2);
	wr(vu + 512 + 18 * 16, 0x2a);
	memcpy(before_vu, vu, sizeof(vu));
	assert(batch320_prepare(vu, memory, 126));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(batch320_prepared(vu, memory, 126));
	assert(ttt_fp_get() == saved);
	for (i = 0; i < 2; i++)
	{
		p = (126 + 233 + i * 3) * 16;
		assert(rd(memory + p) == 0 && rd(memory + p + 4) == 0 && rd(memory + p + 8) == 0 && fl(memory + p + 12) == 1);
		assert(rd(memory + p + 16) == 128 && rd(memory + p + 28) == 128);
		assert(rd(memory + p + 32) == 1024 + i * 64 && rd(memory + p + 36) == 2048);
		assert(rd(memory + p + 40) == 4096 && rd(memory + p + 44) == 16);
	}
	assert(rd(memory + (126 + 227) * 16) == 16);
	assert(rd(vu + 512 + 5 * 16) == 142 && rd(vu + 512 + 6 * 16) == 362);
	assert(rd(vu + 512 + 7 * 16) == 354 && rd(vu + 512 + 26 * 16) == 0x352);
	assert(fl(vu + 1024) == 68 && fl(vu + 1036) == .5f);
	for (i = 0; i < 4; i++)
		assert(rd(vu + 1152 + i * 4) == 0xa80000);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 70);
	assert(!memcmp(memory, before_memory, (126 + 225) * 16));
	setup(0);
	assert(batch320_prepare(vu, memory, 126));
	assert(batch320_prepared(vu, memory, 126));
	assert(rd(vu + 512 + 6 * 16) == 351 && rd(vu + 16 * 16 + 12) == 64);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 28);
	setup(2);
	wr(memory + (126 + 5) * 16, 2);
	memcpy(memory + 143 * 16, memory + 127 * 16, 5 * 16);
	wr(memory + 147 * 16, 32768);
	assert(batch320_prepare(vu, memory, 126));
	assert(batch320_prepared(vu, memory, 126));
	assert(rd(vu + 512 + 5 * 16) == 148 && rd(vu + 512 + 6 * 16) == 362);
	assert(rd(vu + 24 * 16) == 32768);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 86);
	setup(1);
	wr(memory + 132 * 16 + 8, 0);
	for (i = 0; i < 4; i++)
		memset(memory + ((1023 + i) & 1023) * 16, 0, 16);
	for (i = 0; i < 4; i++)
		setf(memory + ((1023 + i) & 1023) * 16 + i * 4, 1);
	assert(batch320_prepare(vu, memory, 126));
	assert(batch320_prepared(vu, memory, 126));
	assert(rd(vu + 512 + 10 * 16) == 65535 && rd(memory + 359 * 16 + 32) == 1024);
	setup(1);
	wr(memory + 133 * 16, 0x7fc00000);
	wr(memory + 134 * 16, 0x7f800000);
	setf(memory + 135 * 16 + 12, 0);
	setf(memory + 136 * 16 + 12, 0);
	assert(batch320_prepare(vu, memory, 126));
	assert(batch320_prepared(vu, memory, 126));
	assert(rd(vu + 16 * 16 + 12) == 0);
}
static void flat_rejects(void)
{
	unsigned i;
	ttt_fp_state saved = ttt_fp_get();
	for (i = 0; i < 7; i++)
	{
		setup(1);
		if (i == 0)
			wr(memory + 131 * 16, 0x8000u | 44u);
		if (i == 1)
			wr(memory + 132 * 16 + 8, 352);
		if (i == 2)
			wr(memory, 0x7fc00000);
		if (i == 3)
			wr(memory + 135 * 16, 0x7fc00000);
		if (i == 4)
			wr(vu + 512 + 21 * 16, 0x7fc00000);
		if (i == 5)
			wr(vu + 31 * 16, 0x7fc00000);
		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch320_prepare(vu, memory, i == 6 ? 799 : 126));
		assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
		assert(ttt_fp_get() == saved);
	}
}
static void segments(void)
{
	uint64_t cycles;
	unsigned i;
	setup(2);
	wr(memory + (126 + 5) * 16, 2);
	for (i = 0; i < 5; i++)
		memcpy(memory + (142 + 1 + i) * 16, memory + (126 + 1 + i) * 16, 16);
	wr(memory + (142 + 5) * 16, 0x8001);
	memcpy(memory + (142 + 6) * 16, memory + (126 + 6) * 16, 5 * 16);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 171);
	assert(rd(vu + 512 + 5 * 16) == 153 && rd(vu + 512 + 6 * 16) == 370);
	assert(rd(memory + 369 * 16) == 0x8001 && rd(memory + 371 * 16) == 48);
}
static void empty_tail(void)
{
	uint64_t cycles;
	unsigned i;
	setup(2);
	wr(memory + (126 + 5) * 16, 2);
	for (i = 0; i < 5; i++)
		memcpy(memory + (142 + 1 + i) * 16, memory + (126 + 1 + i) * 16, 16);
	wr(memory + (142 + 5) * 16, 0x8000);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 129 && rd(vu + 512 + 5 * 16) == 148 && rd(vu + 512 + 6 * 16) == 362);
	assert(!memcmp(vu + 24 * 16, memory + (142 + 5) * 16, 16));
	for (i = 1; i < 4; i++)
		assert(!memcmp(vu + (24 + i) * 16, memory + (142 + 1 + i) * 16, 16));
	assert(fl(vu + 14 * 16) == 34 && fl(vu + 15 * 16) == 34 && fl(vu + 10 * 16) == 1);
}
static void conversion(void)
{
	setup(0);
	setf(vu + 16 * 16, 1.0e30f);
	setf(vu + 16 * 16 + 4, -1.0e30f);
	wr(vu + 16 * 16 + 8, 0x7fc00000u);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	assert(rd(memory + 353 * 16) == 0x7fffffffu && rd(memory + 353 * 16 + 4) == 0x80000000u && rd(memory + 353 * 16 + 8) == 0x7fffffffu);
}
static void rejects(void)
{
	ttt_fp_state csr = ttt_fp_get();
	setup(2);
	setf(memory + 3 * 16 + 12, 0);
	setf(memory + 18 * 16 + 12, 0);
	memcpy(before_memory, memory, sizeof(memory));
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(ttt_fp_get() == csr && !memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	setup(2);
	wr(memory + 4 * 16, 0x7fc00000u);
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	setup(2);
	wr(memory + (126 + 6) * 16 + 8, 352);
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	setup(2);
	wr(vu + 16 * 16 + 12, 0xffc00000u);
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	setup(129);
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	setup(2);
	assert(!batch564_prepare(vu, memory, 799, &positions[0][0]));
}
static void empty(void)
{
	uint64_t cycles;
	setup(0);
	setf(vu + 512 + 22 * 16, .5f);
	setf(vu + 1120, .25f);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 34 && fl(vu + 512 + 22 * 16) == .5f && fl(vu + 1120) == .25f);
}
#endif
#ifdef TTT_VU1_NATIVE
static void setup_programs(void)
{
	static const unsigned dest[15] = {10, 11, 12, 13, 2, 3, 4, 5, 6, 7, 8, 28, 29, 30, 21};
	static const unsigned src[15] = {0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15};
	unsigned j, c;
	ttt_fp_state csr = ttt_fp_get();
	uint64_t cycles = 19;
	setup(2);
	for (j = 0; j < 16; j++)
		for (c = 0; c < 4; c++)
			setf(memory + (126 + j) * 16 + c * 4, (float)(j * 4 + c));
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
	for (j = 0; j < 15; j++)
		memcpy(before_vu + dest[j] * 16, memory + (126 + src[j]) * 16, 16);
	setf(before_vu + 31 * 16 + 8, 43);
	wr(before_vu + 512 + 5 * 16, 126);
	wr(before_vu + 512 + 7 * 16, 0x306);
	wr(before_vu + 512 + 26 * 16, 0x45);
	memcpy(before_vu + 1080, &cycles, 8);
	assert(batch032(vu, memory, 126));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(ttt_fp_get() == csr);
	assert(!batch032(vu, memory, 1009));
	wr(memory + 136 * 16 + 12, 0x7fc00000);
	assert(!batch032(vu, memory, 126) && !memcmp(vu, before_vu, sizeof(vu)));
	batch55a(vu, memory);
	memcpy(before_vu + 5 * 16, memory + 126 * 16, 64);
	wr(before_vu + 512 + 7 * 16, 0x320);
	wr(before_vu + 512 + 26 * 16, 0x560);
	cycles = 25;
	memcpy(before_vu + 1080, &cycles, 8);
	assert(!memcmp(vu, before_vu, sizeof(vu)) && ttt_fp_get() == csr);
}
#endif
#ifdef TTT_VU1_NATIVE
static float mesh_positions[TTT_VU1_MESH_MAX_VERTICES][4];
static struct spherical_cache mesh_cache;
static void mesh_setup(unsigned top, unsigned count)
{
	unsigned i, c;
	memset(vu, 0, sizeof(vu));
	memset(memory, 0x5a, sizeof(memory));
	setf(vu + 12, 1);
	for (c = 0; c < 4; c++)
		setf(vu + 16 + c * 4, 1);
	for (i = 0; i < 3; i++)
	{
		setf(vu + (2 + i) * 16 + i * 4, 1);
		setf(vu + (5 + i) * 16 + i * 4, 1);
	}
	for (i = 0; i < 4; i++)
		setf(vu + (10 + i) * 16 + i * 4, 1);
	setf(vu + 5 * 16 + 12, .25f);
	setf(vu + 6 * 16 + 12, .5f);
	for (c = 0; c < 3; c++)
	{
		setf(vu + 8 * 16 + c * 4, .125f);
		setf(vu + 31 * 16 + c * 4, 1);
	}
	setf(vu + 8 * 16 + 12, 1);
	setf(vu + 9 * 16 + 8, 255);
	setf(vu + 512 + 22 * 16, 1);
	setf(vu + 1120, .5f);
	for (i = 0; i < 10; i++)
		memset(memory + (top + i) * 16, 0, 16);
	wr(memory + top * 16, 0x80);
	for (i = 1; i < 5; i++)
		for (c = 0; c < 4; c++)
			wr(memory + (top + i) * 16 + c * 4, 0x12340000u + i * 16u + c);
	wr(memory + (top + 5) * 16, count | 32768u);
	for (i = 0; i < count; i++)
	{
		unsigned p = top + 6 + 4 * i;
		memset(memory + p * 16, 0, 64);
		wr(memory + p * 16, 64);
		wr(memory + p * 16 + 4, 96);
		wr(memory + p * 16 + 8, 128);
		wr(memory + p * 16 + 12, 255);
		setf(memory + (p + 1) * 16, .25f);
		setf(memory + (p + 1) * 16 + 4, .5f);
		setf(memory + (p + 2) * 16, .5f);
		setf(memory + (p + 2) * 16 + 4, .25f);
		setf(memory + (p + 2) * 16 + 8, .125f);
		setf(memory + (p + 3) * 16, i == 0 ? 3.0f : .25f);
		setf(memory + (p + 3) * 16 + 4, .5f);
		setf(memory + (p + 3) * 16 + 8, .75f);
		setf(memory + (p + 3) * 16 + 12, 1);
	}
}
static void mesh_packet(void)
{
	unsigned top, i, c, base, out;
	ttt_fp_state saved = ttt_fp_get();
	uint64_t cycles;
	for (top = 0; top <= 512; top += 512)
	{
		mesh_setup(top, 4);
		memcpy(before_memory, memory, sizeof(memory));
		assert(batch050_prepare(vu, memory, top, &mesh_positions[0][0]));
		assert(ttt_fp_get() == saved);
		assert(batch050_prepared(vu, memory, top, &mesh_positions[0][0]));
		assert(ttt_fp_get() == saved);
		base = top + 262;
		assert(!memcmp(memory + base * 16, before_memory + (top + 1) * 16, 80));
		for (i = 0; i < 4; i++)
		{
			out = base + 5 + i * 3;
			assert(fl(memory + out * 16) == .25f && fl(memory + out * 16 + 4) == .5f);
			assert(fl(memory + out * 16 + 8) == 1 && fl(memory + out * 16 + 12) == 0);
			assert(rd(memory + (out + 1) * 16) == 32 && rd(memory + (out + 1) * 16 + 4) == 24);
			assert(rd(memory + (out + 1) * 16 + 8) == 16 && rd(memory + (out + 1) * 16 + 12) == 255);
			assert(rd(memory + (out + 2) * 16) == (i == 0 ? 48u : 4u));
			assert(rd(memory + (out + 2) * 16 + 4) == 8 && rd(memory + (out + 2) * 16 + 8) == 12);
			assert(rd(memory + (out + 2) * 16 + 12) == (i < 3 ? 32780u : 12u));
		}
		assert(!memcmp(memory, before_memory, base * 16));
		assert(!memcmp(memory + (base + 17) * 16, before_memory + (base + 17) * 16, sizeof(memory) - (base + 17) * 16));
		for (c = 0; c < 4; c++)
			assert(rd(vu + 1152 + c * 4) == 0x40000u);
		assert(rd(vu + 512 + 18 * 16) == 0x40000u);
		assert(rd(vu + 512 + 26 * 16) == 0xb4 && rd(vu + 512 + 5 * 16) == top + 22);
		assert(rd(vu + 512 + 6 * 16) == base + 17 && rd(vu + 512 + 7 * 16) == base);
		assert(fl(vu + 512 + 22 * 16) == 1 && fl(vu + 1120) == 1);
		memcpy(&cycles, vu + 1080, 8);
		assert(cycles == 211);
	}
	mesh_setup(0, 1);
	wr(memory + 6 * 16, 1024);
	wr(memory + 6 * 16 + 4, 1024);
	wr(memory + 6 * 16 + 8, 1024);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(memory + 268 * 16) == 255 && rd(memory + 268 * 16 + 4) == 255 && rd(memory + 268 * 16 + 8) == 128);
	mesh_setup(0, 1);
	for (c = 0; c < 3; c++)
		wr(vu + (2 + c) * 16, 0x80000000u);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 19 * 16) == 0);
	mesh_setup(512, TTT_VU1_MESH_MAX_VERTICES);
	assert(batch050_prepare(vu, memory, 512, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 512, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 6 * 16) == 965);
	mesh_setup(0, 1);
	wr(memory + 5 * 16, 1);
	memset(memory + 10 * 16, 0, 6 * 16);
	wr(memory + 15 * 16, 32768u);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 117 && rd(vu + 512 + 5 * 16) == 16 && rd(vu + 512 + 6 * 16) == 270);
	mesh_setup(0, 0);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 23 && fl(vu + 1120) == .5f);
}
/* Direct-color meshes must bypass lighting and color conversion, even
 * when lower-priority projected/lighting flags are present. */
static void mesh_unlit(void)
{
	unsigned top, flags, i;
	ttt_fp_state saved = ttt_fp_get();
	uint64_t cycles;
	for (top = 0; top <= 512; top += 512)
		for (flags = 0x10; flags <= 0x150; flags += 0x140)
		{
			mesh_setup(top, 4);
			wr(memory + top * 16, flags);
			wr(memory + (top + 6) * 16, 0x7fc01234u);
			memcpy(before_memory, memory, sizeof(memory));
			assert(batch050_prepare(vu, memory, top, &mesh_positions[0][0]) == 17);
			assert(batch050_prepared(vu, memory, top, &mesh_positions[0][0]));
			for (i = 0; i < 4; i++)
				assert(!memcmp(memory + (top + 268 + 3 * i) * 16, before_memory + (top + 6 + 4 * i) * 16, 16));
			assert(rd(vu + 512 + 11 * 16) == 0x10 && rd(vu + 512 + 26 * 16) == 0xda);
			assert(!memcmp(memory, before_memory, (top + 262) * 16));
			assert(!memcmp(vu + 18 * 16, before_memory + (top + 8) * 16, 16));
			assert(!memcmp(vu + 19 * 16, before_memory + (top + 4) * 16, 16));
			assert(!memcmp(vu + 25 * 16, before_memory + (top + 2) * 16, 16));
			assert(!memcmp(vu + 26 * 16, before_memory + (top + 3) * 16, 16));
			memcpy(&cycles, vu + 1080, 8);
			assert(cycles == 171 && ttt_fp_get() == saved);
		}
}
/* The clipped-only preflight must never enter the arctangent branch.
 * Rejection leaves all architectural state and borrowed input intact. */
static void mesh_spherical_clipped(void)
{
	unsigned top, i;
	ttt_fp_state saved = ttt_fp_get();
	uint64_t cycles;
	for (top = 0; top <= 512; top += 512)
	{
		mesh_setup(top, 4);
		wr(memory + top * 16, 4);
		for (i = 0; i < 4; i++)
			setf(memory + (top + 9 + 4 * i) * 16, 3);
		memcpy(before_memory, memory, sizeof(memory));
		assert(batch050_prepare_native(vu, memory, top, &mesh_positions[0][0], &mesh_cache, 1) == 33);
		assert(batch050_prepare(vu, memory, top, &mesh_positions[0][0]) == 33);
		assert(batch050_prepared(vu, memory, top, &mesh_positions[0][0]));
		assert(rd(vu + 512 + 26 * 16) == 0x246 && rd(vu + 512 + 11 * 16) == 0x400);
		for (i = 0; i < 4; i++)
			assert(rd(memory + (top + 269 + 3 * i) * 16 + 12) == 32780u);
		assert(!memcmp(memory, before_memory, (top + 262) * 16));
		memcpy(&cycles, vu + 1080, 8);
		assert(cycles == 219 && ttt_fp_get() == saved);
		mesh_setup(top, 4);
		wr(memory + top * 16, 4);
		memcpy(before_memory, memory, sizeof(memory));
		memcpy(before_vu, vu, sizeof(vu));
		assert(!batch050_prepare(vu, memory, top, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
		assert(ttt_fp_get() == saved);
	}
}
static void mesh_spherical_angular(void)
{
	unsigned i;
	ttt_fp_state saved = ttt_fp_get();
	mesh_setup(0, 4);
	wr(memory, 4);
	wr(memory + 5 * 16, 4);
	memset(memory + 22 * 16, 0, 6 * 16);
	wr(memory + 22 * 16, 0x200);
	wr(memory + 27 * 16, 32769);
	memcpy(memory + 28 * 16, memory + 6 * 16, 4 * 16);
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 255);
	memcpy(before_memory, memory, sizeof(memory));
	memcpy(before_vu, vu, sizeof(vu));
	assert(batch050_angular_prepare(vu, memory, 0, &mesh_positions[0][0], &mesh_cache) == 97);
	assert(batch050_angular_prepared(vu, memory, 0, &mesh_positions[0][0], &mesh_cache));
	/* The mode bit makes the wrap branch unconditional, even when its
  * sign-mask result is zero. The fourth vertex leaves clip history. */
	assert(fl(memory + (267 + 9) * 16) == 1);
	assert(ttt_fp_get() == saved && rd(vu + 512 + 26 * 16) == 0xb4);
	memcpy(vu, before_vu, sizeof(vu));
	memcpy(memory, before_memory, sizeof(memory));
	setf(vu + 21 * 16, 1.25f);
	setf(vu + 21 * 16 + 4, .5f);
	setf(vu + 21 * 16 + 8, 1.75f);
	for (i = 0; i < 4; i++)
		memset(memory + (8 + 4 * i) * 16, 0, 12);
	assert(batch050_angular_prepare(vu, memory, 0, &mesh_positions[0][0], &mesh_cache) == 97);
	assert(batch050_angular_prepared(vu, memory, 0, &mesh_positions[0][0], &mesh_cache));
	/* Equal reflected X/Z magnitudes give ratio zero: EATAN is pi/4. */
	assert(rd(vu + 512 + 23 * 16) == 0x3f490fdbu);
	assert(ttt_fp_get() == saved);
	memcpy(vu, before_vu, sizeof(vu));
	memcpy(memory, before_memory, sizeof(memory));
	setf(vu + 21 * 16, .25f);
	setf(vu + 21 * 16 + 4, 1.5f);
	setf(vu + 21 * 16 + 8, .75f);
	memset(memory + 20 * 16, 0, 12);
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
	assert(!batch050_angular_prepare(vu, memory, 0, &mesh_positions[0][0], &mesh_cache));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(ttt_fp_get() == saved);
}
/* Neither MAC-dependent exit makes the unread STATUS flag live. */
static void mesh_spherical_status(unsigned negative_z, unsigned initial_status)
{
	unsigned i;
	mesh_setup(0, 4);
	wr(memory, 4);
	wr(memory + 5 * 16, 4);
	memset(memory + 22 * 16, 0, 6 * 16);
	wr(memory + 22 * 16, 0x200);
	wr(memory + 27 * 16, 32769);
	memcpy(memory + 28 * 16, memory + 6 * 16, 4 * 16);
	setf(vu + 21 * 16, negative_z ? -.75f : 1.25f);
	setf(vu + 21 * 16 + 4, 1.5f);
	setf(vu + 21 * 16 + 8, negative_z ? 1.75f : -.25f);
	setf(vu + 9 * 16 + 4, .1591549f);
	setf(vu + 9 * 16 + 12, 1);
	for (i = 0; i < 4; i++)
	{
		wr(vu + 1168 + i * 4, initial_status);
		setf(memory + (8 + 4 * i) * 16, negative_z ? 1 : 0);
		setf(memory + (8 + 4 * i) * 16 + 4, negative_z ? 0 : 1);
		setf(memory + (8 + 4 * i) * 16 + 8, 0);
		setf(memory + (8 + 4 * i) * 16 + 12, -1);
	}
	wr(vu + 512 + 16 * 16, initial_status ? 0xc0 : 0);
	assert(batch050_status_ready(vu));
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
	assert(batch050_prepare_native(vu, memory, 0, &mesh_positions[0][0], &mesh_cache, 1) == 97);
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(batch050_angular_prepare(vu, memory, 0, &mesh_positions[0][0], &mesh_cache) == 97);
	assert(batch050_angular_prepared(vu, memory, 0, &mesh_positions[0][0], &mesh_cache));
	assert(rd(vu + 512 + 16 * 16) == (initial_status ? 0xc0u : 0u));
	for (i = 0; i < 4; i++)
		assert(rd(vu + 1168 + i * 4) == initial_status);
}
static void mesh_status_boundary(void)
{
	unsigned i;
	mesh_setup(0, 1);
	assert(batch050_status_ready(vu));
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 0xff);
	assert(!batch050_status_ready(vu));
	wr(vu + 512 + 16 * 16, 0xc0);
	assert(batch050_status_ready(vu));
	for (i = 1; i < 4; i++)
	{
		wr(vu + 1168 + i * 4, 0x10ff);
		assert(!batch050_status_ready(vu));
		wr(vu + 1168 + i * 4, 0xff);
	}
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 0xc00ff);
	wr(vu + 512 + 16 * 16, 0xf0);
	assert(!batch050_status_ready(vu));
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 0x300ff);
	wr(vu + 512 + 16 * 16, 0xcc);
	assert(batch050_status_ready(vu));
}
static void mesh_variants(void)
{
	unsigned i;
	uint64_t cycles;
	mesh_setup(0, 4);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
	mesh_setup(0, 4);
	wr(memory, 0xc0);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	wr(before_vu + 512 + 10 * 16, 0xc0);
	wr(before_vu + 512 + 11 * 16, 0x40);
	memcpy(&cycles, before_vu + 1080, 8);
	cycles -= 4;
	memcpy(before_vu + 1080, &cycles, 8);
	wr(before_memory, 0xc0);
	assert(!memcmp(vu, before_vu, sizeof(vu)));
	assert(!memcmp(memory, before_memory, sizeof(memory)));

	mesh_setup(0, 1);
	wr(memory, 1);
	for (i = 0; i < 3; i++)
		setf(vu + (28 + i) * 16 + i * 4, 1);
	setf(vu + 512 + 21 * 16, 128);
	setf(vu + 9 * 16, 2);
	setf(vu + 9 * 16 + 12, .25f);
	setf(vu + 8 * 16 + 12, .5f);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 3);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(fl(memory + 267 * 16) == 1.25f);
	assert(fl(memory + 267 * 16 + 4) == .75f);
	assert(fl(memory + 267 * 16 + 8) == 1);
	for (i = 0; i < 3; i++)
		assert(rd(memory + 268 * 16 + i * 4) == 128);
	assert(rd(memory + 268 * 16 + 12) == 64);
	assert(rd(vu + 512 + 11 * 16) == 1);
	assert(rd(vu + 512 + 26 * 16) == 0x193);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 72);
	for (i = 0; i < 4; i++)
	{
		mesh_setup(0, 1);
		wr(memory, 1);
		wr(vu + (i == 3 ? 512 + 21 * 16 : (28 + i) * 16), 0x7fc00000);
		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)));
		assert(!memcmp(memory, before_memory, sizeof(memory)));
	}
}
static void reflection_setup(void)
{
	mesh_setup(0, 1);
	wr(memory, 8);
	setf(memory + 9 * 16, 0);
	setf(memory + 9 * 16 + 4, 0);
	setf(memory + 9 * 16 + 8, 1);
	setf(memory + 8 * 16, 1);
	setf(memory + 8 * 16 + 4, 0);
	setf(memory + 8 * 16 + 8, 0);
	wr(memory + 3 * 16 + 12, 0);
	setf(vu + 31 * 16 + 12, 1);
	setf(vu + 2 * 16 + 12, 1);
	setf(vu + 9 * 16 + 12, .5f);
	setf(vu + 512 + 23 * 16, .25f);
	setf(vu + 1124, .125f);
}
static void mesh_reflection(void)
{
	unsigned i;
	uint64_t cycles;
	reflection_setup();
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 5);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(fl(memory + 267 * 16) == 0);
	assert(fl(memory + 267 * 16 + 4) == .5f);
	assert(fl(memory + 267 * 16 + 8) == 1);
	assert(rd(memory + 268 * 16) == 64);
	assert(rd(memory + 268 * 16 + 4) == 96);
	assert(rd(memory + 268 * 16 + 8) == 128);
	assert(rd(memory + 268 * 16 + 12) == 255);
	assert(fl(vu + 512 + 23 * 16) == 1);
	assert(fl(vu + 1124) == .25f);
	assert(fl(vu + 18 * 16) == 2);
	assert(fl(vu + 1024) == -1);
	assert(rd(vu + 512 + 11 * 16) == 8);
	assert(rd(vu + 512 + 26 * 16) == 0x16c);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 95);
	reflection_setup();
	setf(memory + 9 * 16, 3);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 5);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(fl(memory + 267 * 16) == 0);
	assert(fl(memory + 267 * 16 + 4) == 0);
	assert(fl(memory + 267 * 16 + 8) == 0);
	assert((rd(memory + 269 * 16 + 12) & 32768u) != 0);
	assert(fl(vu + 18 * 16) == 1);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 80);
	for (i = 0; i < 4; i++)
	{
		reflection_setup();
		if (i == 0)
			wr(vu + 21 * 16, 0x7fc00000);
		if (i == 1)
			setf(memory + 9 * 16 + 8, 0);
		if (i == 2)
			setf(memory + 8 * 16, 2097152);
		if (i == 3)
			wr(memory + 3 * 16 + 12, 0x7fc00000);
		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)));
		assert(!memcmp(memory, before_memory, sizeof(memory)));
	}
}
static void projected_setup(void)
{
	unsigned i;
	mesh_setup(0, 1);
	wr(memory, 0x100);
	for (i = 0; i < 3; i++)
		setf(memory + 9 * 16 + i * 4, .5f);
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 255);
	wr(vu + 512 + 16 * 16, 0xc0);
	setf(vu + 16 * 16 + 12, 1.5f);
}
static void mesh_projected(void)
{
	unsigned i;
	uint64_t cycles;
	projected_setup();
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 9);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(fl(memory + 267 * 16) == .25f && fl(memory + 267 * 16 + 4) == .5f);
	assert(fl(memory + 267 * 16 + 8) == 1);
	assert(rd(memory + 268 * 16) == 64 && rd(memory + 268 * 16 + 12) == 255);
	assert(rd(memory + 269 * 16) == 8 && rd(memory + 269 * 16 + 4) == 8);
	assert(rd(memory + 269 * 16 + 8) == 0 && rd(memory + 269 * 16 + 12) == 0);
	assert(rd(vu + 16 * 16 + 12) == 24);
	assert(fl(vu + 22 * 16 + 12) == 2);
	assert(rd(vu + 512 + 16 * 16) == 192 && rd(vu + 512 + 17 * 16) == 0);
	assert(rd(vu + 512 + 11 * 16) == 0x100 && rd(vu + 512 + 26 * 16) == 0x126);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 95);
	projected_setup();
	setf(vu + 13 * 16 + 12, -1);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 9);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(fl(vu + 19 * 16 + 8) == 16);
	assert(rd(memory + 269 * 16 + 12) == 65535);
	assert(rd(vu + 512 + 17 * 16) == 16 && rd(vu + 512 + 16 * 16) == 192);
	for (i = 0; i < 4; i++)
		assert(rd(vu + 1136 + i * 4) == 16 && rd(vu + 1168 + i * 4) == 0xff);
	projected_setup();
	setf(memory + 9 * 16 + 8, -3);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 9);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(memory + 269 * 16 + 12) == 0);
	assert((rd(vu + 512 + 18 * 16) & 32u) != 0);
	mesh_setup(0, 1);
	wr(memory, 0x140);
	assert(batch050_prepare(vu, memory, 0, &mesh_positions[0][0]) == 1);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 11 * 16) == 0x40 && rd(vu + 512 + 26 * 16) == 0xb4);
	for (i = 0; i < 4; i++)
	{
		projected_setup();
		if (i == 0)
			wr(vu + 1168, 0);
		if (i == 1)
			wr(vu + 1172, 0);
		if (i == 2)
			wr(vu + 1140, 1);
		if (i == 3)
			wr(vu + 16 * 16 + 12, 0x7fc00000);
		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)));
		assert(!memcmp(memory, before_memory, sizeof(memory)));
	}
	projected_setup();
	for (i = 0; i < 4; i++)
		wr(vu + 1168 + i * 4, 0);
	wr(vu + 512 + 16 * 16, 0);
	assert(batch050_status_ready(vu));
	assert(batch050_prepare_native(vu, memory, 0, &mesh_positions[0][0], &mesh_cache, 0) == 9);
	assert(batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 16 * 16) == 0);
	for (i = 0; i < 4; i++)
		assert(rd(vu + 1168 + i * 4) == 0);

}
static void textured_setup(unsigned top, unsigned count)
{
	unsigned i;
	mesh_setup(top, count);
	for (i = 0; i < 3; i++)
		setf(vu + (28 + i) * 16 + i * 4, 1);
	setf(vu + 16 * 16 + 12, .5f);
	setf(vu + 20 * 16, 16);
	setf(vu + 20 * 16 + 4, 32);
	setf(vu + 20 * 16 + 8, 64);
	setf(vu + 512 + 21 * 16, 128);
	wr(vu + 512 + 13 * 16, 32768);
	for (i = 0; i < count; i++)
	{
		setf(memory + (top + 9 + i * 4) * 16, .25f + .25f * (float)i);
		setf(memory + (top + 9 + i * 4) * 16 + 4, .5f + .25f * (float)i);
		setf(memory + (top + 9 + i * 4) * 16 + 8, .75f + .125f * (float)i);
	}
}
static void textured_packet(void)
{
	unsigned i, p;
	ttt_fp_state saved = ttt_fp_get();
	uint64_t cycles;
	textured_setup(0, 2);
	memcpy(before_vu, vu, sizeof(vu));
	memcpy(before_memory, memory, sizeof(memory));
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(ttt_fp_get() == saved);
	for (i = 0; i < 2; i++)
	{
		p = (267 + i * 3) * 16;
		assert(fl(memory + p) == .25f + .25f * (float)i);
		assert(fl(memory + p + 4) == .5f + .25f * (float)i && fl(memory + p + 8) == 1);
		assert(rd(memory + p + 16) == 16 && rd(memory + p + 20) == 32 && rd(memory + p + 28) == 128);
		assert(rd(memory + p + 32) == 4 + i * 4 && rd(memory + p + 36) == 8 + i * 4);
		assert(rd(memory + p + 40) == 12 + i * 2 && rd(memory + p + 44) == 0);
	}
	assert(rd(vu + 512 + 5 * 16) == 14 && rd(vu + 512 + 6 * 16) == 270);
	assert(rd(vu + 512 + 4 * 16) == 8 && rd(vu + 512 + 3 * 16) == 3);
	assert(rd(vu + 512 + 26 * 16) == 0x3a2 && rd(vu + 17 * 16 + 12) == 8);
	assert(fl(vu + 16 * 16 + 12) == .5f && fl(vu + 1024) == .5f);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 72);
	textured_setup(0, 1);
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 6 * 16) == 267 && rd(vu + 512 + 3 * 16) == 8);
	assert(rd(memory + 269 * 16) == 4);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 56);
	textured_setup(0, 0);
	wr(vu + 512 + 4 * 16, 7);
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 6 * 16) == 259 && rd(vu + 512 + 4 * 16) == 7);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 38);
	textured_setup(0, 2);
	wr(memory + 5 * 16, 2);
	memcpy(memory + 15 * 16, memory + 1 * 16, 5 * 16);
	wr(memory + 19 * 16, 32768);
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(vu + 512 + 5 * 16) == 20 && rd(vu + 512 + 6 * 16) == 270);
	assert(rd(memory + 268 * 16) == 0 && rd(memory + 268 * 16 + 12) == 128);
	memcpy(&cycles, vu + 1080, 8);
	assert(cycles == 87);
	textured_setup(0, 3);
	setf(memory + 9 * 16, 3);
	wr(vu + 512 + 18 * 16, 0xffffff);
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(memory + 269 * 16 + 12) == 32768);
	assert(rd(memory + 272 * 16 + 12) == 65535 && rd(memory + 275 * 16 + 12) == 65535);
	assert(rd(vu + 512 + 11 * 16) == 32768 && rd(vu + 512 + 18 * 16) == 4096);
	textured_setup(512, TTT_VU1_MESH_MAX_VERTICES);
	assert(batch3a2_prepare(vu, memory, 512, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 512, &mesh_positions[0][0]));
	textured_setup(0, 1);
	wr(vu + 20 * 16, 0x7fc00000);
	wr(vu + 20 * 16 + 4, 0xffc00000);
	assert(batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]));
	assert(batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]));
	assert(rd(memory + 268 * 16) == 0x7fffffff && rd(memory + 268 * 16 + 4) == 0x80000000);
}
static void textured_rejects(void)
{
	unsigned i;
	ttt_fp_state saved = ttt_fp_get();
	for (i = 0; i < 8; i++)
	{
		textured_setup(0, 1);
		if (i == 0)
			setf(vu + 13 * 16 + 12, 0);
		if (i == 1)
			wr(vu + 16 * 16, 0x7fc00000);
		if (i == 2)
			wr(vu + 18 * 16, 0x7fc00000);
		if (i == 3)
			wr(vu + 25 * 16, 0x7fc00000);
		if (i == 4)
			wr(vu + 28 * 16, 0x7f800000);
		if (i == 5)
			wr(memory + 9 * 16, 0x7fc00000);
		if (i == 6)
			wr(memory + 5 * 16, 0x8000u | 63u);
		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch3a2_prepare(vu, memory, i == 7 ? 768 : 0, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
		assert(ttt_fp_get() == saved);
	}
}
static void mesh_rejects(void)
{
	unsigned i;
	ttt_fp_state saved = ttt_fp_get();
	for (i = 0; i < 9; i++)
	{
		mesh_setup(0, 2);
		if (i == 0)
			wr(memory, 2);
		if (i == 1)
			wr(memory + 5 * 16, 0x807fu);
		if (i == 2)
			wr(vu + 10 * 16, 0x7fc00000);
		if (i == 3)
			wr(memory + 7 * 16, 0x7fc00000);
		if (i == 4)
			wr(memory + 8 * 16, 0x7f800000);
		if (i == 5)
			setf(vu + 13 * 16 + 12, 0);
		if (i == 7)
		{
			wr(memory + 5 * 16, 2);
			wr(memory + 14 * 16, 2);
			wr(memory + 19 * 16, 32768u);
		}
		if (i == 8)
		{
			wr(memory + 5 * 16, 32768u);
			wr(vu + 512 + 18 * 16, 1);
		}

		memcpy(before_vu, vu, sizeof(vu));
		memcpy(before_memory, memory, sizeof(memory));
		assert(!batch050_prepare(vu, memory, i == 6 ? 769 : 0, &mesh_positions[0][0]));
		assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
		assert(ttt_fp_get() == saved);
	}
}
#endif

#ifdef TTT_VU1_NATIVE
static void projection_depth_range(void)
{
	unsigned c, i, skin;
	static const unsigned bad[] = {0x52800001u, 0x7f800000u, 0x7fc00000u, 0xff800000u};
	for (skin = 0; skin < 2; skin++)
	{
		if (skin)
			textured_setup(0, 1);
		else
			mesh_setup(0, 1);
		/* Exact powers of two: projected Z is 2^32 / 2^16 and
		 * FTOI4 must publish 2^20. */
		wr(vu + 13 * 16 + 8, 0x4f800000u);
		wr(vu + 13 * 16 + 12, 0x47800000u);
		assert(skin ? batch3a2_prepare(vu, memory, 0, &mesh_positions[0][0]) :
			batch050_prepare(vu, memory, 0, &mesh_positions[0][0]));
		assert(skin ? batch3a2_prepared(vu, memory, 0, &mesh_positions[0][0]) :
			batch050_prepared(vu, memory, 0, &mesh_positions[0][0]));
		assert(rd(memory + 269 * 16 + 8) == 1048576u);
	}
	for (c = 0; c < 4; c++)
	{
		unsigned char v[16];
		memset(v, 0, sizeof(v));
		wr(v + c * 4, c == 2 ? 0x52800000u : 0x4e800000u);
		assert(finite_projection_vec(v));
		wr(v + c * 4, c == 2 ? 0x52800001u : 0x4e800001u);
		assert(!finite_projection_vec(v));
		for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		{
			wr(v + c * 4, bad[i]);
			assert(!finite_projection_vec(v));
		}
	}
}
#endif

#include "../tttground640/cases.h"
#ifdef TTT_VU1_NATIVE
/* The batches' DIV and roots must be the recompilers' to the bit: with VU
 * Exact Divide off those add the console divider's likelier last digit
 * (microVU_Lower.inl mVUdivRound, mVUsqrtRound), and a batch that kept
 * the host's truncated quotient let VU1's half of a calculation drift an
 * ulp from VU0's, which flickered the whole scene in Tekken Tag at 120
 * fps. These are tests/vuexact's div rows, which hold the recompilers on
 * x86 and arm64 to the same values: DIV truncated and +1 in both
 * quotient widths, roots for both exponent parities, and RSQRT (root,
 * then divide) with each of the two digits. */
static void last_digit(void)
{
	static const unsigned rows[20][4] = {
		{ 0, 0x3F800000u, 0x426C0000u, 0x3C8AD8F3u }, { 0, 0x3F800000u, 0x42740000u, 0x3C864B8Bu },
		{ 0, 0xC227C491u, 0x405A021Bu, 0xC145011Cu }, { 0, 0x399E2F28u, 0xC0F6F356u, 0xB823FB19u },
		{ 0, 0xB954424Eu, 0xBD41EEF0u, 0x3B8C1866u }, { 0, 0x3F94A12Eu, 0xBF935298u, 0xBF8122B4u },
		{ 0, 0x3F800000u, 0x458ED01Fu, 0x3965726Bu }, { 0, 0x3F800000u, 0x468ED01Fu, 0x3865726Bu },
		{ 1, 0, 0x3DDCD3B0u, 0x3EA81FDEu }, { 1, 0, 0x3DDFA981u, 0x3EA93349u },
		{ 1, 0, 0x3B6D29B2u, 0x3D7666C8u }, { 1, 0, 0x390270D8u, 0x3C36BCB2u },
		{ 1, 0, 0x482887C5u, 0x43CFB5F6u }, { 1, 0, 0x3E4210A7u, 0x3EDEE43Eu },
		{ 2, 0xBB280062u, 0x3DDCD3B0u, 0xBBFFD00Fu }, { 2, 0x37929F8Fu, 0x41D0D408u, 0x366595BBu },
		{ 2, 0x3EC370E1u, 0x3DDFA981u, 0x3F93D9DBu }, { 2, 0x3BAEACF6u, 0x439E4598u, 0x399D15D4u },
		{ 2, 0x3F800000u, 0x3E4210A7u, 0x40130360u }, { 2, 0x3F800000u, 0x439E4598u, 0x3D663854u },
	};
	ttt_fp_state saved = ttt_fp_get();
	unsigned k;
	ttt_fp_enter();
	for (k = 0; k < 20; k++)
	{
		const unsigned* row = rows[k];
		const float got = row[0] == 0 ? dv(bitsf(row[1]), bitsf(row[2]))
		                : row[0] == 1 ? sq(bitsf(row[2]))
		                              : dv(bitsf(row[1]), sq(bitsf(row[2])));
		if (fbits(got) != row[3])
		{
			ttt_fp_restore(saved);
			fprintf(stderr, "tttnativevu1: row %u: %08x, want %08x\n", k, fbits(got), row[3]);
			assert(0);
		}
	}
	ttt_fp_restore(saved);
}
#endif

int main(void)
{
#ifdef TTT_VU1_NATIVE
	unsigned r;
	ttt_fp_state saved = ttt_fp_get();
	last_digit();
	for (r = 0; r < 4; r++)
	{
		ttt_fp_restore(test_rounding(saved, r));
		packet();
		flat_packet();
		flat_rejects();
		rejects();
		empty();
		segments();
		conversion();
		empty_tail();
		setup_programs();
		mesh_packet();
		mesh_rejects();
		mesh_variants();
		mesh_unlit();
		mesh_spherical_clipped();
		mesh_spherical_angular();
		mesh_status_boundary();
		mesh_spherical_status(0, 0xff);
		mesh_spherical_status(0, 0);
		mesh_spherical_status(1, 0xff);
		mesh_spherical_status(1, 0);
		mesh_reflection();
		mesh_projected();
		textured_packet();
		textured_rejects();
		projection_depth_range();
  test_ground640();
	}
	ttt_fp_restore(saved);
	puts("tttnativevu1: last digits, mesh/skinning packets/registers/cycles, borrowed inputs, bounds/numeric fallback and FP restoration passed");
#else
	puts("tttnativevu1: unsupported hosts retain the original VU provider");
#endif
	return 0;
}
