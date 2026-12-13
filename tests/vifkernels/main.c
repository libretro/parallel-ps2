/* Every generic VIF unpack kernel (x86/newVif_UnpackSSE.c, nVifUpk:
 * signed and unsigned, masked and not, each format and write cycle) as
 * emitted code, at each ISA level the host can execute (tests/eeisa.h).
 *
 * Natively the kernels made for SSE2, SSSE3, AVX2 and AVX-512 must write
 * exactly what the SSE4.1 kernels write for the same input, old output
 * and mask rows, and keep xmm6-xmm15. Under tests/eesse2gate only the
 * SSE2 kernels run, where an instruction above SSE2 faults.
 *
 * The masked V4-5 kernels call mVUmergeRegs, which lives in the microVU
 * unit; the copy below carries the same SSE4.1 and SSE2 choice. */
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
#include "common/CpuFeatures.h"
#include "x86/newVif_UnpackSSE.h"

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

SysMainMemory* GetVmMemory(void) { return &s_mem; }
void code_reserve_init(struct CodeReserve* r) { memset(r, 0, sizeof(*r)); }
void code_reserve_assign(struct CodeReserve* r, const VirtualMemoryManager* a, size_t off, size_t size)
{
	(void)a; (void)off;
#ifdef _WIN32
	r->baseptr = (u8*)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
	/* near the (non-PIE) image, as the core places it: blocks call the
	 * dispatchers rel32 */
	static uptr hint = 0x40000000;
	r->baseptr = (u8*)mmap((void*)hint, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (r->baseptr == (u8*)MAP_FAILED)
		r->baseptr = NULL;
	hint += (size + 0xffff) & ~(uptr)0xffff;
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
#include "../eeisa.h"

/* lanes of dest that survive a merge with xyzw (x = 8 ... w = 1) */
static PCSX2_ALIGN(16) u32 s_keep[16][4];
static void init_keep(void)
{
	int m, l;
	for (m = 0; m < 16; m++)
		for (l = 0; l < 4; l++)
			s_keep[m][l] = (m & (8 >> l)) ? 0 : 0xffffffffu;
}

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
	else if (CPU_HAS_SSE41)
	{
		xyzw = ((xyzw & 1) << 3) | ((xyzw & 2) << 1) | ((xyzw & 4) >> 1) | ((xyzw & 8) >> 3);
		xe_blendps_xxi(dest, src, xyzw);
	}
	else
	{
		/* dest ^= src; dest &= ~mask; dest ^= src */
		xe_xorps_xx(dest, src);
		xe_andps_xm(dest, &s_keep[xyzw][0]);
		xe_xorps_xx(dest, src);
	}
}
void VifUnpackSSE_doMaskWrite_Dynarec(void) { abort(); }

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


static u32 rng = 0x2468ace1;
static u32 rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

#define NK ((2 * 2 * 16) * 4)
#define NRUNS 24
static PCSX2_ALIGN(16) u32 s_src[NRUNS][8];
static PCSX2_ALIGN(16) u32 s_old[NRUNS][4];
static PCSX2_ALIGN(16) u32 s_mask[NRUNS][3][4][4];
static PCSX2_ALIGN(16) u32 s_ref[NK][NRUNS][4];
static PCSX2_ALIGN(16) u8 junk[160];
static PCSX2_ALIGN(16) u8 after[160];

int main(void)
{
	int isa, k, r, l, failures = 0, ran = 0, compared = 0, have_ref = 0;

	init_keep();
	for (r = 0; r < NRUNS; r++)
	{
		for (l = 0; l < 8; l++)
			s_src[r][l] = rnd();
		for (l = 0; l < 4; l++)
			s_old[r][l] = rnd();
		for (k = 0; k < 48; k++)
			(&s_mask[r][0][0][0])[k] = rnd();
	}
	for (l = 0; l < (int)sizeof(junk); l++)
		junk[l] = (u8)(rnd() | 1);

	/* SSE4.1 first: its kernels are the reference */
	for (isa = 2; isa >= -2; isa--)
	{
		const int level = isa >= 0 ? isa : (isa == -1 ? 3 : 4);
		if (!eeisa_select(level))
			continue;
		VifUnpackSSE_Destroy();
		VifUnpackSSE_Init();
		for (k = 0; k < NK; k++)
		{
			const int fmt = (k / 4) % 16;
			if (!nVifUpk[k] || fmt == 3 || fmt == 7 || fmt == 11)
				continue; /* no kernel for the unused format codes */
			for (r = 0; r < NRUNS; r++)
			{
				PCSX2_ALIGN(16) u32 dst[4];
				memcpy(nVifMask, s_mask[r], sizeof(nVifMask));
				memcpy(dst, s_old[r], 16);
				call_checked((const void*)nVifUpk[k], dst, s_src[r], junk, after);
				ran++;
				if (memcmp(junk, after, sizeof(junk)) != 0)
				{
					if (failures < 20)
						printf("  FAIL %s kernel %d: xmm6-xmm15 not kept\n", kEeIsaName[level], k);
					failures++;
				}
				if (level == 2)
					memcpy(s_ref[k][r], dst, 16);
				else if (have_ref)
				{
					compared++;
					if (memcmp(s_ref[k][r], dst, 16) != 0)
					{
						if (failures < 20)
							printf("  FAIL %s kernel %d (usn %d mask %d fmt %d cl %d) run %d: %08x %08x %08x %08x, sse4.1 %08x %08x %08x %08x\n",
								kEeIsaName[level], k, k / 128, (k / 64) & 1, (k / 4) % 16, k % 4, r,
								dst[0], dst[1], dst[2], dst[3],
								s_ref[k][r][0], s_ref[k][r][1], s_ref[k][r][2], s_ref[k][r][3]);
						failures++;
					}
				}
			}
		}
		if (level == 2)
			have_ref = 1;
	}

	printf("vifkernels: %d kernel runs, %d compared with SSE4.1, %d failure(s)\n", ran, compared, failures);
	return failures != 0;
}
