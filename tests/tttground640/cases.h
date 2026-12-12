#ifdef TTT_VU1_NATIVE
static unsigned char test640_vu[1680], test640_mem[16384], test640_saved_vu[1680], test640_saved_mem[16384];
static float test640_positions[TTT_VU1_GROUND_MAX_VERTICES][4], test640_basis[4];
static void test640_sf(void* p, float f) { memcpy(p, &f, 4); }
static void test640_setup(unsigned top, unsigned n)
{
	unsigned i, j;
	static const unsigned controls[] = {5, 6, 7, 8, 21, 28, 29, 30};
	memset(test640_vu, 0, sizeof(test640_vu));
	memset(test640_mem, 0, sizeof(test640_mem));
	test640_sf(test640_vu + 12, 1);
	for (i = 0; i < 4; i++)
		test640_sf(test640_vu + 16 + i * 4, 1);
	for (i = 0; i < 8; i++)
		test640_sf(test640_vu + controls[i] * 16 + 8, 1);
	test640_sf(test640_vu + 6 * 16 + 12, 255);
	test640_sf(test640_vu + 8 * 16 + 12, 1);
	test640_sf(test640_vu + 9 * 16 + 8, 255);
	for (i = 0; i < 4; i++)
		test640_sf(test640_vu + (10 + i) * 16 + i * 4, 1);
	for (i = 0; i < 3; i++)
		test640_sf(test640_vu + 31 * 16 + i * 4, 1);
	test640_sf(test640_vu + 512 + 21 * 16, 128);
	wr(test640_vu + 512 + 12 * 16, 32767);
	wr(test640_vu + 512 + 13 * 16, 32768);
	wr(test640_vu + 18 * 16, 11);
	wr(test640_vu + 18 * 16 + 4, 22);
	wr(test640_vu + 18 * 16 + 8, 33);
	wr(test640_vu + 18 * 16 + 12, 44);
	for (i = 1; i <= 5; i++)
		for (j = 0; j < 4; j++)
			wr(test640_mem + (top + i) * 16 + j * 4, 0x100u * i + j);
	wr(test640_mem + (top + 5) * 16, 32768u | n);
	for (i = 0; i < n; i++)
	{
		test640_sf(test640_mem + (top + 7 + i * 4) * 16, 2);
		test640_sf(test640_mem + (top + 7 + i * 4) * 16 + 4, 3);
		test640_sf(test640_mem + (top + 7 + i * 4) * 16 + 8, 99);
		test640_sf(test640_mem + (top + 9 + i * 4) * 16 + 12, 1);
	}
}
static void test640_accepted(unsigned top, unsigned n)
{
	unsigned d = top + 267u;
	ttt_fp_state caller = ttt_fp_get();
	test640_setup(top, n);
	assert(batch640_prepare(test640_vu, test640_mem, top, &test640_positions[0][0], test640_basis));
	assert(ttt_fp_get() == caller);
	assert(batch640_prepared(test640_vu, test640_mem, top, &test640_positions[0][0], test640_basis));
	assert(ttt_fp_get() == caller);
	assert(rd(test640_vu + 512 + 26 * 16) == 0x694);
	assert(rd(test640_vu + 512 + 5 * 16) == top + 6 + 4 * n);
	if (n)
	{
		assert(rd(test640_mem + (d + 2) * 16) == 0);
		assert(rd(test640_mem + (d + 2) * 16 + 4) == 0);
		assert(rd(test640_mem + (d + 2) * 16 + 8) == 128);
		assert(rd(test640_mem + (d + 2) * 16 + 12) == 0x8ff0);
		assert(fl(test640_mem + d * 16) == 2 && fl(test640_mem + d * 16 + 4) == 3 && fl(test640_mem + d * 16 + 8) == 1);
		assert(rd(test640_mem + (d + 1) * 16) == 128);
	}
	assert(rd(test640_vu + 1080) == 48 * n + 36 - (n ? 0 : 2));
}
static void test640_declined(unsigned top)
{
	ttt_fp_state caller = ttt_fp_get();
	memcpy(test640_saved_vu, test640_vu, sizeof(test640_vu));
	memcpy(test640_saved_mem, test640_mem, sizeof(test640_mem));
	assert(!batch640_prepare(test640_vu, test640_mem, top, &test640_positions[0][0], test640_basis));
	assert(ttt_fp_get() == caller);
	assert(!memcmp(test640_vu, test640_saved_vu, sizeof(test640_vu)) && !memcmp(test640_mem, test640_saved_mem, sizeof(test640_mem)));
}
static void test640_chains(void)
{
	unsigned p = 0;
	unsigned i;
	test640_setup(0, 1);
	/* Two disjoint one-vertex strips exercise the carried/delayed output. */
	wr(test640_mem + 5 * 16, 1);
	p = 10;
	wr(test640_mem + (p + 5) * 16, 0x8001);
	test640_sf(test640_mem + (p + 7) * 16, 2);
	test640_sf(test640_mem + (p + 7) * 16 + 4, 3);
	assert(batch640_prepare(test640_vu, test640_mem, 0, &test640_positions[0][0], test640_basis));
	assert(batch640_prepared(test640_vu, test640_mem, 0, &test640_positions[0][0], test640_basis));
	assert(rd(test640_vu + 1080) == 48 * 2 + 18 * 2 + 18);
	assert(rd(test640_vu + 512 + 6 * 16) == 259 + 8 + 8);
	/* Header/input corruption must decline before changing architectural state. */
	test640_setup(0, 1);
	wr(test640_mem + 5 * 16, 0x803f);
	test640_declined(0);
	test640_setup(0, 1);
	wr(test640_mem + 9 * 16, 0x3f800001);
	test640_declined(0);
	test640_setup(0, 1);
	wr(test640_mem + 7 * 16, 0x7fc00000);
	test640_declined(0);
	test640_setup(0, 1);
	wr(test640_vu + 28 * 16, 0x7f800000);
	test640_declined(0);
	test640_setup(0, 1);
	for (i = 0; i < 4; i++)
		test640_sf(test640_vu + (10 + i) * 16 + 12, 0);
	test640_declined(0);
	test640_setup(0, 1);
	test640_declined(513);
}
static void test_ground640(void)
{
	test640_accepted(0, 0);
	test640_accepted(0, 1);
	test640_accepted(512, 4);
	test640_chains();
}
#endif
