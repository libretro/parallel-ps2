/* Instantiated separately so angular scratch registers do not inflate
 * the hot legacy kernel. This file intentionally has no include guard. */
#ifdef TTT_SPHERICAL_ANGULAR
static int batch050_angular_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top, const float* __restrict positions, const struct spherical_cache* cache)
#else
static int batch050_prepared(unsigned char* __restrict vu, unsigned char* __restrict mem, unsigned top, const float* __restrict positions)
#endif
{
	unsigned p = top, d = top + 262, base = d, segments = 0, total = 0, vertex = 0, n, header, flags, i, c, lastn = 0, clip = 0;
	ttt_fp_state csr;
	int cycle_adjust = 0;
	unsigned mac = 0, status = rd(vu + 1168), arch, endpc, projected_ran = 0;
	float *v = (float*)vu, normal[4], pos[4], lit[4], color[4], acc[4], screen[4], xyz[4], uv[4], q = fl(vu + 512 + 22 * 16), oldq = fl(vu + 1120);
	float delta[3], sum, reciprocal = fl(vu + 512 + 23 * 16), oldp = fl(vu + 1124), tx, tz;
	uint64_t cyc;
	csr = ttt_fp_get();
	ttt_fp_enter();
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
				reciprocal = dv(1, ttt_sqrt(sum));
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

			/* Preflight proves all numeric bounds and the regular-tail flag
			 * interface before a spherical arctangent path can be entered. */
#ifdef TTT_SPHERICAL_ANGULAR
			if (flags & 4u)
			{
				unsigned angular_vertex = 0, swap = 0, sx = 0, sz = 0, raw_mac = 0, azimuth_flags = 0;
				for (c = 0; c < 3; c++)
					delta[c] = v[21 * 4 + c] - fl(mem + (p + 3u) * 16u + c * 4u);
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
				}
				if (screen[3] > v[9 * 4 + 2])
					screen[3] = v[9 * 4 + 2];
				if (screen[3] <= v[0])
					screen[3] = v[0];
				clip = mesh_clip(clip, xyz, v[3]);
				oldp = reciprocal;
				if (clip & 0x3ffffu)
				{
					sum = add(add(mul(delta[0], delta[0]), mul(delta[1], delta[1])), mul(delta[2], delta[2]));
					reciprocal = dv(1, ttt_sqrt(sum));
				}
				else
					reciprocal = cache->reciprocal[vertex - 1u];
				sum = reciprocal;
				for (c = 0; c < 3; c++)
					delta[c] = mul(delta[c], reciprocal);

				convert(screen, 0, 0, 16);
				if (!(clip & 0x3ffffu))
				{
					angular_vertex = 1;
					load(v, 18, mem, p + 2);
					for (c = 1; c < 3; c++)
						v[26 * 4 + c] = mul(v[18 * 4 + c], delta[c]);
					acc[0] = add(mul(v[18 * 4], delta[0]), mul(v[4 + 1], v[26 * 4 + 1]));
					v[26 * 4] = add(acc[0], mul(v[4 + 2], v[26 * 4 + 2]));
					for (c = 0; c < 3; c++)
						v[18 * 4 + c] = add(v[18 * 4 + c], v[18 * 4 + c]);
					for (c = 0; c < 3; c++)
					{
						acc[c] = mul(v[18 * 4 + c], v[26 * 4]);
						v[18 * 4 + c] = acc[c] - mul(v[4 + c], delta[c]);
					}
					for (c = 0; c < 4; c++)
						wr(v + 26 * 4 + c, rd(v + 18 * 4 + c) & 0x7fffffffu);
					swap = (rd(v + 26 * 4) & 0x7fffffffu) < (rd(v + 26 * 4 + 2) & 0x7fffffffu);
					for (c = 0; c < 4; c++)
						normal[c] = v[18 * 4 + c] - (swap ? v[0] : v[c]);
					raw_mac = reflection_mac(normal, 15);
					sx = (rd(v + 18 * 4) & 0x80000000u) != 0;
					sz = (rd(v + 18 * 4 + 2) & 0x80000000u) != 0;
					if (swap)
					{
						v[26 * 4 + 1] = add(v[0], v[26 * 4]);
						v[26 * 4] = add(v[0], v[26 * 4 + 2]);
					}
					oldp = reciprocal;
					reciprocal = cache->angle[vertex - 1u];
					v[18 * 4] = reciprocal;
					if (swap)
					{
						acc[0] = mul(v[18 * 4], v[9 * 4 + 1]);
						v[18 * 4] = acc[0] - mul(v[4], v[9 * 4 + 3]);
						v[18 * 4] = v[0] - v[18 * 4];
					}
					else
						v[18 * 4] = mul(v[18 * 4], v[9 * 4 + 1]);
					if (sx)
						v[18 * 4] = v[4] - v[18 * 4];
					if (sz)
						v[18 * 4] = v[0] - v[18 * 4];
					mac = reflection_mac(v + 18 * 4, 8);
					for (c = 0; c < 2; c++)
					{
						acc[c] = mul(v[18 * 4 + c], v[9 * 4 + 3]);
						uv[c] = add(acc[c], mul(v[4 + c], v[9 * 4 + 3]));
					}
					/* Match the original outgoing instances at a regular lit
                     * tail. Direct spherical endings retain the linker. */
					azimuth_flags = reflection_mac(acc, 12);
					status = (status & 0xfff000ffu) | (((sz || swap) ? azimuth_flags : raw_mac) << 8);
					if (!sz)
						mac = azimuth_flags;
					projected_ran = 1;
					/* VI11 adds 0x400 before the wrap branch, making it
                     * unconditional even when the sign-mask result is zero. */
					uv[1] = v[1] - uv[1];
					uv[0] = add(uv[0], v[3]);
					/* WAITP and register stalls are included: ABS and final
                     * UV each stall three cycles, Z sign correction two. */
					cycle_adjust += (swap ? 156 : 149) - 37 - (sx ? 0 : 4) - (sz ? 0 : 2) + 2 * (int)sz;
				}
				uv[2] = v[4 + 2];
				for (c = 0; c < 3; c++)
					uv[c] = mul(uv[c], q);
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
					memcpy(v + 22 * 4, delta, 12);
					v[22 * 4 + 3] = sum;
					memcpy(v + 24 * 4, uv, 16);
					if (!angular_vertex)
						load(v, 18, mem, p + 2);
					load(v, 14, mem, p + 7);
					if (!angular_vertex)
						for (c = 1; c < 3; c++)
							v[26 * 4 + c] = mul(v[18 * 4 + c], delta[c]);
					wr(vu + 512 + 1 * 16, angular_vertex ? (0x400u | (azimuth_flags & 128u)) : (32768u | (rd(screen + 3) & 65535u)));
					wr(vu + 512 + 2 * 16, angular_vertex ? 128u : (rd(screen + 3) & 65535u));
					wr(vu + 512 + 3 * 16, d);
					wr(vu + 512 + 11 * 16, 0x400u);
				}
				cycle_adjust += 6;
				p += 4;
				d += 3;
				continue;
			}
#else
			if (flags & 4u)
			{
				for (c = 0; c < 3; c++)
					delta[c] = v[21 * 4 + c] - fl(mem + (p + 3u) * 16u + c * 4u);
				sum = add(add(mul(delta[0], delta[0]), mul(delta[1], delta[1])), mul(delta[2], delta[2]));
				oldp = reciprocal;
				reciprocal = dv(1, ttt_sqrt(sum));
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
#endif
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
#elif defined(TTT_VU1_NEON)
			{
				float32x4_t x = vld1q_f32(normal), zero = vdupq_n_f32(0);
				vst1q_f32(normal, vbslq_f32(vcgtq_f32(x, zero), x, zero));
			}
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
#elif defined(TTT_VU1_NEON)
			{
				float32x4_t input = vcvtq_f32_s32(vld1q_s32((const int32_t*)(mem + p * 16))), bias = vsetq_lane_f32(v[0], vld1q_f32(v + 4), 3);
				vst1q_f32(acc, vmulq_f32(vld1q_f32(lit), input));
				vst1q_f32(color, vaddq_f32(vld1q_f32(acc), vmulq_f32(bias, vld1q_f32(v + 8 * 4))));
			}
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
	ttt_fp_restore(csr);
	return 1;
}
