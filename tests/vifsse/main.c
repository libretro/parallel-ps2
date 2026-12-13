/* The x86 VIF unpackers as emitted code: the generic kernels
 * (x86/newVif_UnpackSSE.c, nVifUpk, what an unpack wrapping past the end
 * of VU memory runs) and the dynarec's blocks (x86/newVif_Dynarec.c).
 *
 * - A masked kernel read its three mask rows at 16-byte steps from row 0
 *   instead of a row apart (64 bytes).
 * - The kernels zeroed W from xmm15, which nothing had cleared, and
 *   used xmm7 for the mask merge: both are the caller's on Win64, where
 *   the EE recompiler keeps guest registers in xmm6-xmm15 across a
 *   hardware write.
 * - The dynarec's blocks keep the mask row and mode temp in xmm6 and
 *   xmm7 and restored neither.
 *
 * Each call goes through a trampoline that fills xmm6-xmm15 with junk and
 * checks them afterwards. newVif_Dynarec.c is built with the Win64 frame,
 * which runs on any x86-64 host. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "Common.h"
#include "Vif.h"
#include "Vif_Dma.h"
#include "Vif_Unpack.h"
#include "Vif_Dynarec.h"
#include "VU.h"
#include "MTVU.h"
#include "Config.h"
#include "VirtualMemory.h"
#include "common/emitter/c89ops.h"

PCSX2_THREAD_LOCAL u8* x86Ptr PCSX2_TLS_INITIAL_EXEC;
PCSX2_ALIGN(16) u32 nVifMask[3][4][4];
PCSX2_ALIGN(16) const u8 nVifT[16] = { 4, 2, 1, 0, 8, 4, 2, 0, 12, 6, 3, 0, 16, 8, 4, 2 };
PCSX2_ALIGN(16) nVifCall nVifUpk[(2 * 2 * 16) * 4];
PCSX2_ALIGN(16) vifStruct vif0, vif1;
PCSX2_ALIGN(16) VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
VU_Thread vu1Thread;
Pcsx2Config EmuConfig;
static SysMainMemory s_mem;
static PCSX2_ALIGN(16) u8 s_vu1mem[0x4000];

SysMainMemory* GetVmMemory(void) { return &s_mem; }
/* Built with -msse4.1: the SSE4.1 kernels and blocks (tests/vifkernels
 * runs every ISA level). */
uint64_t cpu_features_get(void) { return RETRO_SIMD_SSSE3 | RETRO_SIMD_SSE4; }
void code_reserve_init(struct CodeReserve* r) { memset(r, 0, sizeof(*r)); }
void code_reserve_assign(struct CodeReserve* r, const VirtualMemoryManager* a, size_t off, size_t size)
{
	(void)a; (void)off;
#ifdef _WIN32
	r->baseptr = (u8*)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
	/* Near the (non-PIE) image, as the core places it: blocks call the
	 * dispatchers rel32. A hint alone can be passed over, so take the
	 * first free spot that lands exactly. */
	uptr at;
	r->baseptr = NULL;
	for (at = 0x20000000; at < 0x70000000 && !r->baseptr; at += 0x1000000)
	{
		void* p = mmap((void*)at, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
			continue;
		if (p == (void*)at)
			r->baseptr = (u8*)p;
		else
			munmap(p, size);
	}
	if (!r->baseptr)
	{
		fprintf(stderr, "no code memory within reach of the image\n");
		abort();
	}
#endif
	r->size = size;
}
void code_reserve_release(struct CodeReserve* r) { (void)r; }
void code_reserve_forbid_modification(struct CodeReserve* r) { (void)r; }
void* memalign_alloc(size_t boundary, size_t size)
{
	void* p = NULL;
#ifdef _WIN32
	p = _aligned_malloc(size, boundary);
#else
	if (posix_memalign(&p, boundary, size))
		p = NULL;
#endif
	return p;
}
void memalign_free(void* p)
{
#ifdef _WIN32
	_aligned_free(p);
#else
	free(p);
#endif
}
void _nVifUnpack(int idx, const u8* data, uint mode, bool isFill)
{
	(void)idx; (void)data; (void)mode; (void)isFill;
	fprintf(stderr, "vifsse: the dynarec fell back to _nVifUnpack\n");
	abort();
}
void mVUsaveReg(int reg, struct e_mem ptr, int xyzw, int modXYZW)
{
	(void)reg; (void)ptr; (void)xyzw; (void)modXYZW;
	fprintf(stderr, "vifsse: mVUsaveReg (write protect) is not covered\n");
	abort();
}
/* As microVU_Misc.inl's, for what the VIF passes it (modXYZW 0). */
void mVUmergeRegs(int dest, int src, int xyzw, int modXYZW)
{
	(void)modXYZW;
	xyzw &= 0xf;
	if (dest == src || xyzw == 0)
		return;
	if (xyzw == 0x8)
		xe_movss_xx(dest, src);
	else if (xyzw == 0xf)
		xe_movaps_xx(dest, src);
	else
	{
		xyzw = ((xyzw & 1) << 3) | ((xyzw & 2) << 1) | ((xyzw & 4) >> 1) | ((xyzw & 8) >> 3);
		xe_blendps_xxi(dest, src, xyzw);
	}
}

/* Calls fn(a, b) with xmm6-xmm15 loaded from in, and stores them to out
 * after. */
static void call_checked(const void* fn, const void* a, const void* b, const u8* in, u8* out)
{
#ifdef _WIN32
	register const void* ra __asm__("rcx") = a;
	register const void* rb __asm__("rdx") = b;
#else
	register const void* ra __asm__("rdi") = a;
	register const void* rb __asm__("rsi") = b;
#endif
	register const u8* pin __asm__("r12") = in;
	register u8* pout __asm__("r13") = out;
	register const void* pfn __asm__("r14") = fn;
	__asm__ volatile(
		"movdqu   0(%%r12), %%xmm6\n\t"
		"movdqu  16(%%r12), %%xmm7\n\t"
		"movdqu  32(%%r12), %%xmm8\n\t"
		"movdqu  48(%%r12), %%xmm9\n\t"
		"movdqu  64(%%r12), %%xmm10\n\t"
		"movdqu  80(%%r12), %%xmm11\n\t"
		"movdqu  96(%%r12), %%xmm12\n\t"
		"movdqu 112(%%r12), %%xmm13\n\t"
		"movdqu 128(%%r12), %%xmm14\n\t"
		"movdqu 144(%%r12), %%xmm15\n\t"
		/* past the red zone, 16-aligned at the call, shadow space on Win64 */
		"movq %%rsp, %%r15\n\t"
		"subq $160, %%rsp\n\t"
		"andq $-16, %%rsp\n\t"
		"call *%%r14\n\t"
		"movq %%r15, %%rsp\n\t"
		"movdqu %%xmm6,    0(%%r13)\n\t"
		"movdqu %%xmm7,   16(%%r13)\n\t"
		"movdqu %%xmm8,   32(%%r13)\n\t"
		"movdqu %%xmm9,   48(%%r13)\n\t"
		"movdqu %%xmm10,  64(%%r13)\n\t"
		"movdqu %%xmm11,  80(%%r13)\n\t"
		"movdqu %%xmm12,  96(%%r13)\n\t"
		"movdqu %%xmm13, 112(%%r13)\n\t"
		"movdqu %%xmm14, 128(%%r13)\n\t"
		"movdqu %%xmm15, 144(%%r13)\n\t"
		: "+r"(ra), "+r"(rb)
		: "r"(pin), "r"(pout), "r"(pfn)
		: "rax", "r8", "r9", "r10", "r11", "r15", "memory", "cc",
#ifdef _WIN32
		  "rsi", "rdi",
#else
		  "rcx", "rdx",
#endif
		  "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
		  "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
}

static int failures;
static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

static u32 rng = 0x12345678;
static u32 rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

static PCSX2_ALIGN(16) u8 junk[160];
static PCSX2_ALIGN(16) u8 after[160];

static void kernels(void)
{
	static const int fmts[2] = { 12 /* V4-32 */, 8 /* V3-32 */ };
	int f, c, k, l;

	for (k = 0; k < 3; k++)
		for (c = 0; c < 4; c++)
			for (l = 0; l < 4; l++)
				nVifMask[k][c][l] = rnd();

	for (f = 0; f < 2; f++)
		for (c = 0; c < 4; c++)
		{
			PCSX2_ALIGN(16) u32 src[4];
			PCSX2_ALIGN(16) u32 dst[4];
			PCSX2_ALIGN(16) u32 old[4];
			const nVifCall fn = nVifUpk[((0 * 2 * 16) + 16 + fmts[f]) * 4 + c]; /* signed, masked */
			int ok = 1;
			char what[96];

			for (l = 0; l < 4; l++)
			{
				src[l] = rnd();
				old[l] = dst[l] = rnd();
			}
			call_checked((const void*)fn, dst, src, junk, after);
			for (l = 0; l < 4; l++)
			{
				const u32 unp = (fmts[f] == 8 && l == 3) ? 0 : src[l];
				if (dst[l] != ((unp & nVifMask[0][c][l]) | (old[l] & nVifMask[1][c][l]) | nVifMask[2][c][l]))
					ok = 0;
			}
			sprintf(what, "kernel %s masked, cycle %d: mask rows a row apart%s",
				fmts[f] == 12 ? "V4-32" : "V3-32", c, fmts[f] == 8 ? ", W zero" : "");
			check(ok, what);
			sprintf(what, "kernel %s masked, cycle %d: xmm6-xmm15 kept", fmts[f] == 12 ? "V4-32" : "V3-32", c);
			check(memcmp(junk, after, sizeof(junk)) == 0, what);
		}
}

/* One VIF1 UNPACK through the dynarec, then its block called directly. */
static void dynarec(u32 mode, u32 mask, int cl, int saves, const char* name)
{
	PCSX2_ALIGN(16) u32 src[4 * 4];
	u32 row[4];
	const u32* col;
	u32* out = (u32*)s_vu1mem;
	const u8* block;
	int v, ok = 1;
	char what[96];

	for (v = 0; v < 16; v++)
		src[v] = rnd() & 0x7fffffff;
	memset(s_vu1mem, 0, sizeof(s_vu1mem));
	for (v = 0; v < 4; v++)
	{
		vif1.MaskRow._u32[v] = rnd() & 0x7fffffff;
		vif1.MaskCol._u32[v] = rnd();
	}
	memcpy(row, vif1.MaskRow._u32, sizeof(row));
	col = vif1.MaskCol._u32;

	dVifReserve(1);
	dVifReset(1); /* the block lands at the reserve's start */

	vif1.cmd = 0x60 | 0x10 | 12; /* UNPACK V4-32, masked */
	vif1.usn = 0;
	vif1.tag.addr = 0;
	vif1.start_aligned = 0;
	vif1Regs.num = 4;
	vif1Regs.cycle.cl = (u8)cl;
	vif1Regs.cycle.wl = (u8)cl;
	vif1Regs.mode = mode;
	vif1Regs.mask = mask;

	dvif_unpack(1, (const u8*)src, 0);
	block = nVif[1].recReserve.baseptr;
	memset(s_vu1mem, 0, sizeof(s_vu1mem));
	memcpy(vif1.MaskRow._u32, row, sizeof(row));
	call_checked(block, s_vu1mem, src, junk, after);

	for (v = 0; v < 4; v++)
	{
		const u32* d = &out[v * 4];
		const u32* s = &src[v * 4];
		int l;
		for (l = 0; l < 4; l++)
		{
			const int cyc = v % cl;
			const u32 m = (mask >> (cyc * 8 + l * 2)) & 3;
			u32 want = m == 1 ? row[l] : m == 2 ? col[cyc] : s[l] + (mode ? row[l] : 0);
			if (m == 0 && mode == 2)
				row[l] = want; /* difference mode accumulates in the row */
			if (d[l] != want)
				ok = 0;
		}
	}
	sprintf(what, "dynarec V4-32 %s: masked fields", name);
	check(ok, what);
	if (mode == 2)
	{
		sprintf(what, "dynarec V4-32 %s: row written back", name);
		check(memcmp(vif1.MaskRow._u32, row, sizeof(row)) == 0, what);
	}
	{
		/* sub rsp, 40: the Win64 save, only where the columns take the
		 * volatile registers */
		static const u8 sub_rsp_40[4] = { 0x48, 0x83, 0xec, 0x28 };
		sprintf(what, "dynarec V4-32 %s: %s xmm6/xmm7", name, saves ? "saves" : "does not touch");
		check((memcmp(block, sub_rsp_40, 4) == 0) == saves, what);
	}
	sprintf(what, "dynarec V4-32 %s: xmm6-xmm15 kept", name);
	check(memcmp(junk, after, sizeof(junk)) == 0, what);
}

int main(void)
{
	int i;
	for (i = 0; i < (int)sizeof(junk); i++)
		junk[i] = (u8)(rnd() | 1);
	vuRegs[1].Mem = s_vu1mem;

	VifUnpackSSE_Init();
	kernels();
	/* x data, y row, z column, w data: the columns take xmm2 */
	dynarec(0, 0x24242424, 1, 0, "row and column");
	dynarec(1, 0x24242424, 1, 0, "row and column, offset mode");
	/* x, y, z data, w row: no columns */
	dynarec(0, 0x40404040, 1, 0, "row");
	dynarec(1, 0x40404040, 1, 0, "row, offset mode");
	dynarec(2, 0x40404040, 1, 0, "row, difference mode");
	dynarec(2, 0x24242424, 1, 0, "row and column, difference mode");
	/* columns in all four cycles (CL 4): no volatile register left */
	dynarec(0, 0x06060606, 4, 1, "columns in every cycle");
	dynarec(1, 0x06060606, 4, 1, "columns in every cycle, offset mode");
	dynarec(2, 0x06060606, 4, 1, "columns in every cycle, difference mode");

	printf(failures ? "vifsse: %d failure(s)\n" : "vifsse: ok\n", failures);
	return failures != 0;
}
