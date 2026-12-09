/* Whole VU1 lit two-matrix batches, identified by executable microcode.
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
	float positions[TTT_VU1_MAX_VERTICES][4];
	VURegs* vu = &vuRegs[1];
	pc = vu->VI[REG_TPC].UL;
	if (!native_enabled || (pc != 0x32u && pc != 0x55au && pc != 0x564u) || cycles != vu1RunCycles ||
		!EmuConfig.Speedhacks.vuFlagHack || CHECK_XGKICKHACK || CHECK_VU_EXACTMUL || CHECK_VU_ACC_ADDSUB || CHECK_VU_EXACTDIV ||
		(EmuConfig.Cpu.VU1FPCR.bitmask & 0xFFFFu) != 0xFFC0u || !vu->Mem || !vu->Micro)
		return 0;
	if (!THREAD_VU1 && !(vuRegs[0].VI[REG_VPU_STAT].UL & 0x100u))
		return 0;
	if (pc == 0x564u && rd(&vu->VI[REG_I].UL) != 0x43000000u)
		return 0;
	for (i = 0; i < 4; i++)
		if (vu->VF[0].UL[i] != (i == 3 ? 0x3F800000u : 0u) || (pc == 0x564u && vu->VF[1].UL[i] != 0x3F800000u))
			return 0;
	if ((pc == 0x32u && XXH64(vu->Micro + 0x190u, 19u * 8u, 0) != 0x8300432DD6672492ULL) ||
		(pc == 0x55au && XXH64(vu->Micro + 0x2AD0u, 6u * 8u, 0) != 0x844492542A0C6ABBULL) ||
		(pc == 0x564u && XXH64(vu->Micro + 0x2B20u, 77u * 8u, 0) != 0x40A025010DBEF192ULL))
		return 0;
	if (!lrps2_vu1_native_ready())
		return 0;
	top = THREAD_VU1 ? vu1Thread.vifRegs.top : vif1Regs.top;
	/* Validate every borrow and division before XGKICK publishes anything.
  * Prepared projected positions avoid recomputing that validated work. */
	if (pc == 0x564u && !batch564_prepare((const unsigned char*)vu, vu->Mem, top, &positions[0][0]))
		return 0;
	before = vu->cycle;
	csr = _mm_getcsr();
	_mm_setcsr(EmuConfig.Cpu.VU1FPCR.bitmask);
	if (pc == 0x564u)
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
