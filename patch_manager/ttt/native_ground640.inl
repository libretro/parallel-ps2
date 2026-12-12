/* Whole parameterized ground patches (VU1 0x640), shared by terrain and grass.
 * prepare proves every input/output range and denominator before XGKICK.
 * The owning VU thread borrows inputs through this synchronous batch. */
#define TTT_VU1_GROUND_MAX_VERTICES ((256u - 6u) / 4u)
static void ground640_project(float out[4], float basis[4], const unsigned char* vu, const float param[4])
{
	const float* v = (const float*)vu;
	float u = add(param[0], 1.0f), t = add(param[1], 1.0f), um = param[0] - 1.0f, tm = param[1] - 1.0f;
	float zm = param[2] - 1.0f, zp = 0.0f - add(param[2], 1.0f), b[4], co[8], world[4];
	static const unsigned regs[8] = {5, 6, 7, 8, 28, 29, 30, 21};
	unsigned j;
	b[0] = 0.0f - mul(u, t);
	b[1] = mul(t, um);
	b[2] = 0.0f - mul(um, tm);
	b[3] = mul(tm, u);
	for (j = 0; j < 4; j++)
	{
		co[j] = mul(b[j], zm);
		co[j + 4] = mul(b[j], zp);
		basis[j] = co[j + 4];
	}
#ifdef TTT_VU1_SCALAR
	{
		unsigned c;
		for (c = 0; c < 4; c++)
		{
			world[c] = mul(v[regs[0] * 4 + c], co[0]);
			for (j = 1; j < 8; j++)
				world[c] = add(world[c], mul(v[regs[j] * 4 + c], co[j]));
		}
	}
#elif defined(TTT_VU1_NEON)
	{
		float32x4_t z = vmulq_n_f32(vld1q_f32(v + regs[0] * 4), co[0]);
		for (j = 1; j < 8; j++)
			z = vaddq_f32(z, vmulq_n_f32(vld1q_f32(v + regs[j] * 4), co[j]));
		vst1q_f32(world, z);
	}
#else
	{
		__m128 z = _mm_mul_ps(_mm_loadu_ps(v + regs[0] * 4), _mm_set1_ps(co[0]));
		for (j = 1; j < 8; j++)
			z = _mm_add_ps(z, _mm_mul_ps(_mm_loadu_ps(v + regs[j] * 4), _mm_set1_ps(co[j])));
		_mm_storeu_ps(world, z);
	}
#endif
	transform_pair(out, vu, 10, world, 3, 13, v + 3, 1);
}
static int batch640_prepare(const unsigned char* vu, const unsigned char* mem, unsigned top, float* positions, float* last_basis)
{
	static const unsigned regs[] = {5, 6, 7, 8, 9, 21, 28, 29, 30, 31, 17};
	unsigned p = top, d = top + 259u, segments = 0, total = 0, n, tag, i, j, vertex = 0;
	int result = 0;
	ttt_fp_state csr;
	if (top > 512u || !finite_bound(vu + 512 + 21 * 16))
		return 0;
	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
		if (!finite_vec(vu + regs[i] * 16u))
			return 0;
	for (i = 10; i < 14; i++)
		if (!finite_projection_vec(vu + i * 16u))
			return 0;
	for (;;)
	{
		if (++segments > 42u || p + 6u > top + 256u || d + 8u > 1024u)
			return 0;
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		if (n > TTT_VU1_GROUND_MAX_VERTICES || p + 6u + 4u * n > top + 256u || p + 9u >= 1024u)
			return 0;
		total += n;
		if (total > TTT_VU1_GROUND_MAX_VERTICES)
			return 0;
		if (n)
			d += 5u + 3u * n;
		if (d + 3u > 1024u || d + 8u > top + 512u)
			return 0;
		p += 6u + 4u * n;
		if (!n || (tag & 32768u))
			break;
	}
	csr = ttt_fp_get();
	ttt_fp_enter();
	p = top;
	for (j = 0; j < segments; j++)
	{
		tag = rd(mem + (p + 5u) * 16u) & 65535u;
		n = tag & 32767u;
		p += 6u;
		for (i = 0; i < n; i++, p += 4u)
		{
			const float* param = (const float*)(mem + (p + 3u) * 16u);
			float* out = positions + vertex++ * 4u;
			if (!finite_vec(param) || !finite_vec(mem + (p + 1u) * 16u) ||
				(rd(param) & 0x7fffffffu) > 0x3f800000u || (rd(param + 1) & 0x7fffffffu) > 0x3f800000u ||
				(rd(param + 2) & 0x7fffffffu) > 0x3f800000u)
				goto done;
			ground640_project(out, last_basis, vu, param);
			if (!finite_projection_vec((const unsigned char*)out) || !(out[3] >= 0.00000095367431640625f || out[3] <= -0.00000095367431640625f))
				goto done;
		}
	}
	result = 1;
done:
	ttt_fp_restore(csr);
	return result;
}
/* Checked projected positions are reused here after the prior GIF packet
 * has been published. Delayed output and register/cycle state match the VU. */
static int batch640_prepared(unsigned char* vu, unsigned char* mem, unsigned top, const float* positions, const float* last_basis)
{
	float *v = (float*)vu, acc[4], q = fl(vu + 512 + 22 * 16), oldq = fl(vu + 1120);
	unsigned p = top, d = top + 259, tag = 0, n = 0, total = 0, segments = 0, c, i, vertex = 0, clip = 0, adc = 0, wi = 0, flags = 0;
	ttt_fp_state csr = ttt_fp_get();
	ttt_fp_enter();
	memcpy(acc, vu + 1024, 16);
	wr(vu + 512 + 7 * 16, top + 262);
	for (;;)
	{
		segments++;
		flags = rd(mem + (p & 1023) * 16) & 65535;
		for (c = 0; c < 4; c++)
			v[22 * 4 + c] = mul(v[4 + c], fl(vu + 512 + 21 * 16));
		v[22 * 4 + 3] = mul(v[8 * 4 + 3], fl(vu + 512 + 21 * 16));
		convert(v, 22, 22, 1);
		load(v, 20, mem, p + 1);
		load(v, 25, mem, p + 2);
		load(v, 26, mem, p + 3);
		load(v, 19, mem, p + 4);
		store(mem, d + 3, v, 20);
		store(mem, d + 4, v, 25);
		store(mem, d + 5, v, 26);
		store(mem, d + 6, v, 19);
		tag = rd(mem + ((p + 5) & 1023) * 16) & 65535;
		load(v, 23, mem, p + 5);
		store(mem, d + 7, v, 23);
		load(v, 14, mem, p + 9);
		n = tag & 32767;
		total += n;
		p += 6;
		for (i = 0; i < n; i++)
		{
			store(mem, d + 1, v, 22);
			store(mem, d, v, 24);
			clip = mesh_clip(clip, v + 17 * 4, v[1 * 4 + 3]);
			wi = rd(v + 18 * 4 + 3) & 65535;
			memcpy(mem + ((d + 2) & 1023) * 16, v + 18 * 4, 12);
			adc = ((clip & 0x3ffff) ? rd(vu + 512 + 13 * 16) : 0) | wi;
			wr(mem + ((d + 2) & 1023) * 16 + 12, adc);
			memcpy(v + 15 * 4, positions + vertex++ * 4, 16);
			load(v, 24, mem, p + 1);
			load(v, 14, mem, p + 7);
			acc[3] = add(v[6 * 4 + 3], v[0]);
			v[16 * 4 + 3] = add(acc[3], mul(v[5 * 4 + 3], v[15 * 4 + 3]));
			oldq = q;
			q = dv(v[3], v[15 * 4 + 3]);
			if (v[16 * 4 + 3] > v[9 * 4 + 2])
				v[16 * 4 + 3] = v[9 * 4 + 2];
			for (c = 0; c < 3; c++)
			{
				acc[c] = v[c] - v[3];
				v[16 * 4 + c] = mul(v[15 * 4 + c], q);
			}
			if (v[16 * 4 + 3] < v[0])
				v[16 * 4 + 3] = v[0];
			v[24 * 4 + 2] = v[1 * 4 + 2];
			for (c = 0; c < 3; c++)
				v[24 * 4 + c] = mul(v[24 * 4 + c], q);
			d += i ? 3 : 8;
			for (c = 0; c < 3; c++)
				v[17 * 4 + c] = add(acc[c], mul(v[31 * 4 + c], v[16 * 4 + c]));
			convert(v, 18, 16, 16);
			p += 4;
		}
		if (!n || tag & 32768)
			break;
	}
	clip = mesh_clip(clip, v + 17 * 4, v[1 * 4 + 3]);
	store(mem, d, v, 24);
	memcpy(mem + ((d + 2) & 1023) * 16, v + 18 * 4, 12);
	wi = rd(v + 18 * 4 + 3) & 65535;
	store(mem, d + 1, v, 22);
	adc = ((clip & 0x3ffff) ? rd(vu + 512 + 13 * 16) : 0) | wi;
	wr(mem + ((d + 2) & 1023) * 16 + 12, adc);
	if (n)
	{
		v[19 * 4] = last_basis[0];
		v[19 * 4 + 1] = last_basis[1];
		v[20 * 4] = last_basis[2];
		v[20 * 4 + 1] = last_basis[3];
	}
	memcpy(vu + 1024, acc, 16);
	wr(vu + 512 + 1 * 16, adc);
	wr(vu + 512 + 2 * 16, wi);
	wr(vu + 512 + 4 * 16, 8);
	wr(vu + 512 + 5 * 16, p);
	wr(vu + 512 + 6 * 16, d);
	wr(vu + 512 + 8 * 16, 0);
	wr(vu + 512 + 9 * 16, tag);
	wr(vu + 512 + 10 * 16, flags);
	wr(vu + 512 + 18 * 16, clip);
	for (c = 0; c < 4; c++)
		wr(vu + 1152 + c * 4, clip);
	if (total)
	{
		memcpy(vu + 512 + 22 * 16, &q, 4);
		memcpy(vu + 1120, &oldq, 4);
	}
	setup_cycles(vu, 48 * total + 18 * segments + 18 - (n ? 0 : 2), 0x694);
	ttt_fp_restore(csr);
	return 1;
}
