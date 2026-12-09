#define TTT_VU1_TEST
#include "../../patch_manager/ttt/native_vu1.c"
#include <assert.h>
#include <stdio.h>
#ifdef TTT_VU1_NATIVE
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
	unsigned i, p, csr = _mm_getcsr();
	uint64_t cycles;
	setup(2);
	assert(batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(!memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
	assert(batch564_prepared(vu, memory, 126, &positions[0][0]));
	assert(_mm_getcsr() == csr);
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
	unsigned csr = _mm_getcsr();
	setup(2);
	setf(memory + 3 * 16 + 12, 0);
	setf(memory + 18 * 16 + 12, 0);
	memcpy(before_memory, memory, sizeof(memory));
	assert(!batch564_prepare(vu, memory, 126, &positions[0][0]));
	assert(_mm_getcsr() == csr && !memcmp(vu, before_vu, sizeof(vu)) && !memcmp(memory, before_memory, sizeof(memory)));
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
	unsigned j, c, csr = _mm_getcsr();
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
	assert(_mm_getcsr() == csr);
	assert(!batch032(vu, memory, 1009));
	wr(memory + 136 * 16 + 12, 0x7fc00000);
	assert(!batch032(vu, memory, 126) && !memcmp(vu, before_vu, sizeof(vu)));
	batch55a(vu, memory);
	memcpy(before_vu + 5 * 16, memory + 126 * 16, 64);
	wr(before_vu + 512 + 7 * 16, 0x320);
	wr(before_vu + 512 + 26 * 16, 0x560);
	cycles = 25;
	memcpy(before_vu + 1080, &cycles, 8);
	assert(!memcmp(vu, before_vu, sizeof(vu)) && _mm_getcsr() == csr);
}
#endif
int main(void)
{
#ifdef TTT_VU1_NATIVE
	unsigned r, saved = _mm_getcsr();
	for (r = 0; r < 4; r++)
	{
		_mm_setcsr((saved & ~0x6000u) | (r << 13) | 0x20u);
		packet();
		rejects();
		empty();
		segments();
		conversion();
		empty_tail();
		setup_programs();
	}
	_mm_setcsr(saved);
	puts("tttnativevu1: exact packets/registers/cycles, borrowed inputs, bounds/numeric fallback and FP restoration passed");
#else
	puts("tttnativevu1: unsupported hosts retain the original VU provider");
#endif
	return 0;
}
