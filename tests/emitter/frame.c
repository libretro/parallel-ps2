/* The Win64 frame generated code keeps around itself (c89frame.h) hands
 * xmm6-xmm15, which Win64 makes callee-saved, back to its caller as they
 * were, when the code inside overwrites every xmm register.
 *
 * The frame is built with XE_FRAME_WIN64 set, so it runs on any x86-64
 * host: the code is entered from inline asm that loads xmm6-xmm15 with a
 * pattern, calls it, and stores them back. build.sh also builds it with
 * the SysV frame, which keeps no xmm register, and requires that to fail:
 * it is what shows the check sees a clobber.
 *
 * TEST_SCALAR_FRAME instead checks the scalar IOP frame, a nested Win64
 * call touching its shadow space and volatile SIMD registers, and GPR
 * clobbers within the generated frame. Nonvolatile SIMD stays untouched.
 * GCC and Clang, x86-64; skipped elsewhere. C89 apart from the asm. */
#ifndef XE_FRAME_WIN64
#define XE_FRAME_WIN64 1
#endif

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#if defined(__x86_64__) && defined(__GNUC__)
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef int32_t s32; typedef intptr_t sptr; typedef uintptr_t uptr;
u8* x86Ptr;
#include "common/emitter/c89emit.h"
#include "common/emitter/c89ops.h"
#include "common/emitter/c89frame.h"

static void* exec_alloc(size_t size)
{
#ifdef _WIN32
	return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
	void* p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
#endif
}

#ifdef TEST_SCALAR_FRAME
/* Called under the generated Win64 frame even on a SysV host. Touch every
 * shadow-space slot and check the alignment seen by a real nested call. */
static __attribute__((naked, ms_abi)) int scalar_callback(void)
{
 __asm__ volatile(
  "movq $0, 8(%rsp)\n\t" "movq $0, 16(%rsp)\n\t"
  "movq $0, 24(%rsp)\n\t" "movq $0, 32(%rsp)\n\t"
  "pxor %xmm0,%xmm0\n\t" "pxor %xmm5,%xmm5\n\t"
  "mov %rsp,%rax\n\t" "and $15,%eax\n\t"
  "cmp $8,%eax\n\t" "sete %al\n\t" "movzbl %al,%eax\n\t" "ret");
}
static u32 callback_ok;
#endif
static void enter(void* fn, unsigned char* in, unsigned char* out)
{
 register unsigned char* saved_out __asm__("r12") = out;
	__asm__ volatile(
		"movups   0(%1), %%xmm6\n\t"
		"movups  16(%1), %%xmm7\n\t"
		"movups  32(%1), %%xmm8\n\t"
		"movups  48(%1), %%xmm9\n\t"
		"movups  64(%1), %%xmm10\n\t"
		"movups  80(%1), %%xmm11\n\t"
		"movups  96(%1), %%xmm12\n\t"
		"movups 112(%1), %%xmm13\n\t"
		"movups 128(%1), %%xmm14\n\t"
		"movups 144(%1), %%xmm15\n\t"
		"call *%0\n\t"
		"movups %%xmm6,    0(%2)\n\t"
		"movups %%xmm7,   16(%2)\n\t"
		"movups %%xmm8,   32(%2)\n\t"
		"movups %%xmm9,   48(%2)\n\t"
		"movups %%xmm10,  64(%2)\n\t"
		"movups %%xmm11,  80(%2)\n\t"
		"movups %%xmm12,  96(%2)\n\t"
		"movups %%xmm13, 112(%2)\n\t"
		"movups %%xmm14, 128(%2)\n\t"
		"movups %%xmm15, 144(%2)\n\t"
		:
		: "a"(fn), "b"(in), "r"(saved_out)
		: "memory", "cc", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
		  "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
		  "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
}

int main(void)
{
	unsigned char in[160], out[160];
	u8* code = (u8*)exec_alloc(4096);
	int m_offset, i;

	if (!code)
	{
		printf("frame: no executable memory\n");
		return 1;
	}
	x86Ptr = code;
#ifdef TEST_SCALAR_FRAME
 SCOPED_SCALAR_FRAME_BEGIN(m_offset);
#else
 SCOPED_STACK_FRAME_BEGIN(m_offset);
#endif
#ifdef TEST_SCALAR_FRAME
 for (i = 0; i < 6; i++)
#else
 for (i = 0; i < 16; i++)
#endif
		xe_pxor_xx(i, i);
#ifdef TEST_SCALAR_FRAME
 xe_fastcall0(scalar_callback);
 xe_mov64_ri(XE_DX, (uptr)&callback_ok);
 { struct e_mem xm; E_MEM(xm, XE_DX, -1, 0, 0); xe_mov32_memgr(xm, XE_AX); }
 xe_mov64_ri(XE_BX, 0);
 xe_mov64_ri(XE_BP, 0);
 xe_mov64_ri(12, 0); xe_mov64_ri(13, 0);
 xe_mov64_ri(14, 0); xe_mov64_ri(15, 0);
 xe_mov64_ri(XE_SI, 0); xe_mov64_ri(XE_DI, 0);
 SCOPED_SCALAR_FRAME_END(m_offset);
#else
 SCOPED_STACK_FRAME_END(m_offset);
#endif
	xe_ret();

	for (i = 0; i < 160; i++)
		in[i] = (unsigned char)(0xa5 ^ (i * 29));
	memset(out, 0, sizeof(out));
 enter(code, in, out);
#ifdef TEST_SCALAR_FRAME
 if (!callback_ok) { puts("scalar frame: callback alignment failed"); return 1; }
#endif
	for (i = 0; i < 10; i++)
		if (memcmp(in + i * 16, out + i * 16, 16))
		{
			printf("frame: xmm%d comes back changed (%s frame)\n", 6 + i,
				XE_FRAME_WIN64 ? "Win64" : "SysV");
			return 1;
		}
#ifdef TEST_SCALAR_FRAME
 printf("frame: scalar GPR frame, nested call and untouched xmm6-xmm15 passed (%s)\n",
#else
 printf("frame: xmm6-xmm15 kept across code that overwrites them (%s frame)\n",
#endif
		XE_FRAME_WIN64 ? "Win64" : "SysV");
	return 0;
}
#else
int main(void)
{
	printf("frame: GCC or Clang on x86-64 only; skipped\n");
	return 0;
}
#endif
