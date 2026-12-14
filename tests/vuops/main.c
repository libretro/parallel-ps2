/* VUops.c, the real VU interpreter built as C89, driven through its own
 * dispatch tables with no PS2 test images: the ops whose C++ forms it
 * replaced, and the gamefix it now reads from the hot settings word.
 *
 * ABS goes through applyUnaryFunction, once a template, now a function
 * pointer; CLIP compares sign-flipped words that were static_casts;
 * FTOI saturates exponent-255 inputs by their sign, which std::isnan and
 * std::signbit decided and a bit test now does. vuDouble's clamp of an
 * exponent-255 operand to the largest finite value follows
 * vu0ExtraOverflow through EMU_HOT_VU0_EXTRA_OVERFLOW: off, ESADD of
 * one sees a host NaN; on, it squares the largest float to infinity. */
#include <stdio.h>
#include <string.h>

#include "Common.h"
#include "VUops.h"
#include "Gif_Unit.h"
#include "MTVU.h"
#include "HotConfig.h"
#include "Vif.h"

/* What VUops.c reaches for on paths this never takes: XGKICK, the MTVU
 * handoff and the EE's event queue. */
PCSX2_ALIGN(16) VURegs vuRegs[2];
PCSX2_ALIGN(16) cpuRegisters cpuRegs;
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
VU_Thread vu1Thread;
u32 emu_hot;
void CPU_INT(EE_EventType n, s32 ecycle) { (void)n; (void)ecycle; }
u32 gif_unit_get_packet_size(GIF_PATH pathIdx, u8* pMem, u32 offset, u32 size, bool flush)
{
	(void)pathIdx; (void)pMem; (void)offset; (void)size; (void)flush;
	return 0;
}
u32 gif_unit_transfer(GIF_TRANSFER_TYPE tranType, u8* pMem, u32 size)
{
	(void)tranType; (void)pMem; (void)size;
	return 0;
}

#define FT(r)   ((u32)(r) << 16)
#define FS(r)   ((u32)(r) << 11)
#define DEST(d) ((u32)(d) << 21)
#define FSF(f)  ((u32)(f) << 21)
#define XYZW 0xF
#define DEST_XZ 0xA /* x is bit 3, w bit 0 */
#define DEST_YW 0x5

#define OP_FTOI0 0x17C
#define OP_ABS   0x1FD
#define OP_CLIP  0x1FF
#define OP_ESADD 0x73C
#define OP_ESIN  0x7FC
/* lower ops, bit 31 set: 0x3C-0x3F pick a T3 table, bits 6-10 the op */
#define OP_RNEXT 0x43C
#define OP_RGET  0x43D
#define OP_LQI   0x37C
#define OP_SQI   0x37D
#define OP_SQD   0x37F
#define OP_LQD   0x37E
#define OP_RSQRT 0x3BE
#define OP_DIV   0x3BC
#define OP_SQRT  0x3BD
#define OP_OPMULA 0x2FE
#define OP_XITOP 0x6BD
#define LOWER    0x80000000u

void VDIV(void);
static PCSX2_ALIGN(16) u8 vumem[0x4000];
static int failures;
static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

static void upper(u32 code)
{
	vuRegs[0].code = code;
	VU0_UPPER_OPCODE[code & 0x3f]();
}

static void lower(u32 code)
{
	vuRegs[0].code = code;
	VU0_LOWER_OPCODE[code >> 25]();
}

static void set_vf(int r, u32 x, u32 y, u32 z, u32 w)
{
	vuRegs[0].VF[r].i.x = x;
	vuRegs[0].VF[r].i.y = y;
	vuRegs[0].VF[r].i.z = z;
	vuRegs[0].VF[r].i.w = w;
}

static u32 p_bits(void)
{
	u32 b;
	memcpy(&b, &vuRegs[0].p.F, sizeof(b));
	return b;
}

int main(void)
{
	VURegs* vu = &vuRegs[0];

	/* ABS: the sign bit only, NaN payloads kept, and only where the
	 * destination mask says; VF0 is never written. */
	set_vf(1, 0xbf800000, 0xc0000000, 0x80000000, 0xffc00001);
	set_vf(2, 0x11111111, 0x22222222, 0x33333333, 0x44444444);
	upper(OP_ABS | DEST(DEST_YW) | FT(2) | FS(1));
	check(vu->VF[2].i.x == 0x11111111 && vu->VF[2].i.y == 0x40000000
		&& vu->VF[2].i.z == 0x33333333 && vu->VF[2].i.w == 0x7fc00001,
		"ABS clears the sign of the masked fields only, NaN payload kept");
	upper(OP_ABS | DEST(DEST_XZ) | FT(2) | FS(1));
	check(vu->VF[2].i.x == 0x3f800000 && vu->VF[2].i.z == 0x00000000 && vu->VF[2].i.y == 0x40000000,
		"ABS of x and z, y left as it was");
	set_vf(0, 0, 0, 0, 0x3f800000);
	upper(OP_ABS | DEST(XYZW) | FT(0) | FS(1));
	check(vu->VF[0].i.w == 0x3f800000, "ABS to VF0 writes nothing");

	/* CLIP x, y, z against |w|: +x over, -y under, z inside. */
	vu->clipflag = 0;
	set_vf(3, 0x40000000, 0xc0000000, 0x3f000000, 0);
	set_vf(4, 0, 0, 0, 0xbf800000);
	upper(OP_CLIP | DEST(XYZW) | FT(4) | FS(3));
	check(vu->clipflag == (0x01 | 0x08), "CLIP: +x over, -y under, z within |w|");
	upper(OP_CLIP | DEST(XYZW) | FT(4) | FS(3));
	check(vu->clipflag == ((0x01 | 0x08) << 6 | 0x01 | 0x08), "CLIP shifts the last judgement up");
	/* A denormal w is the largest denormal: only normals clip. */
	set_vf(4, 0, 0, 0, 0x00000001);
	set_vf(3, 0x00400000, 0x00800000, 0, 0);
	vu->clipflag = 0;
	upper(OP_CLIP | DEST(XYZW) | FT(4) | FS(3));
	check(vu->clipflag == 0x04, "CLIP: a denormal w lets denormals through, not normals");

	/* FTOI0 saturates the exponent-255 patterns by sign. */
	set_vf(5, 0x7fffffff, 0xffffffff, 0x3fc00000, 0xcf800000);
	upper(OP_FTOI0 | DEST(XYZW) | FT(6) | FS(5));
	check(vu->VF[6].SL[0] == 2147483647 && vu->VF[6].SL[1] == -2147483647 - 1,
		"FTOI0: exponent 255 saturates by sign");
	check(vu->VF[6].SL[2] == 1 && vu->VF[6].SL[3] == -2147483647 - 1,
		"FTOI0: 1.5 truncates to 1, -2^32 saturates");

	/* vuDouble's clamp, from the hot word, through ESIN (x in lane x). */
	set_vf(7, 0x7f800001, 0, 0, 0);
	emu_hot = 0;
	lower(0x80000000u | OP_ESIN | FS(7));
	check((p_bits() & 0x7f800000) == 0x7f800000 && (p_bits() & 0x007fffff) != 0,
		"vu0ExtraOverflow off: ESIN of an exponent-255 x is a NaN");
	emu_hot = EMU_HOT_VU0_EXTRA_OVERFLOW;
	lower(0x80000000u | OP_ESIN | FS(7));
	check(p_bits() == 0x7f7fffff, "vu0ExtraOverflow on: x clamps, and so does ESIN's result");

	/* ESADD runs in PS2 arithmetic, the switch or not: an exponent-255
	 * lane is finite and its square saturates, as on the console
	 * (ps2autotests efu.expected: ESADD of 0x7f800001 is 0x7fffffff) */
	emu_hot = 0;
	lower(0x80000000u | OP_ESADD | FS(7));
	check(p_bits() == 0x7fffffff, "ESADD of an exponent-255 x saturates, switch off");
	emu_hot = EMU_HOT_VU0_EXTRA_OVERFLOW;
	lower(0x80000000u | OP_ESADD | FS(7));
	check(p_bits() == 0x7fffffff, "ESADD of an exponent-255 x saturates, switch on");

	/* RNEXT steps R whatever it writes, VF0 included (PCSX2/pcsx2#15250):
	 * 0x3fad0015 steps to 0x3fda002b on hardware. */
	vu->Mem = vumem;
	vu->VI[REG_R].UL = 0x3fad0015;
	set_vf(0, 0, 0, 0, 0x3f800000);
	lower(LOWER | OP_RNEXT | DEST(XYZW) | FT(0));
	check(vu->VI[REG_R].UL == 0x3fda002b, "RNEXT to VF0 still advances R");
	check(vu->VF[0].i.x == 0 && vu->VF[0].i.w == 0x3f800000, "RNEXT to VF0 writes nothing");
	lower(LOWER | OP_RGET | DEST(DEST_XZ) | FT(8));
	check(vu->VF[8].i.x == 0x3fda002b && vu->VF[8].i.z == 0x3fda002b, "RGET reads the advanced R");

	/* LQI/SQI/SQD step VI by the 4-bit index: a field of 16 is VI0,
	 * which stays zero. */
	vu->VI[0].UL = 0;
	lower(LOWER | OP_LQI | DEST(XYZW) | FT(9) | FS(16));
	check(vu->VI[0].UL == 0, "LQI with is=16 leaves VI0 zero");
	lower(LOWER | OP_SQI | DEST(XYZW) | FT(16) | FS(9));
	check(vu->VI[0].UL == 0, "SQI with it=16 leaves VI0 zero");
	lower(LOWER | OP_SQD | DEST(XYZW) | FT(16) | FS(9));
	check(vu->VI[0].UL == 0, "SQD with it=16 leaves VI0 zero");
	vu->VI[3].UL = 5;
	lower(LOWER | OP_SQI | DEST(XYZW) | FT(3) | FS(9));
	check(vu->VI[3].UL == 6, "SQI still steps a real VI");

	/* LQD/SQD through VI0 address VI0 - 1, the last quadword (0x3ff0 on
	 * VU1's 16 KB), and leave VI0 zero. On VU1: VU0's wraps into its
	 * window onto VU1's registers. */
	{
		VURegs* v1 = &vuRegs[1];
		v1->Mem = vumem;
		memset(vumem, 0, sizeof(vumem));
		((u32*)vumem)[0x3ff0 / 4] = 0x12345678;
		v1->VI[0].UL = 0;
		v1->code = LOWER | OP_LQD | DEST(8) | FT(10) | FS(0);
		VU1_LOWER_OPCODE[v1->code >> 25]();
		check(v1->VF[10].i.x == 0x12345678 && v1->VI[0].UL == 0, "LQD through VI0 loads the last quadword");
		v1->VF[11].i.x = 0xcafef00d;
		v1->code = LOWER | OP_SQD | DEST(8) | FT(0) | FS(11);
		VU1_LOWER_OPCODE[v1->code >> 25]();
		check(((u32*)vumem)[0x3ff0 / 4] == 0xcafef00d && v1->VI[0].UL == 0, "SQD through VI0 stores the last quadword");
		vu->Mem = vumem;
	}

	/* RSQRT 0/0: Q saturated as the model has it (was 0); I alone, as
	 * DIV's 0/0, the model and both recompilers have it (was I and D) */
	set_vf(12, 0, 0, 0, 0);
	vu->statusflag = 0;
	lower(LOWER | OP_RSQRT | FT(12) | FS(12));
	check(vu->q.UL == 0x7fffffff && (vu->statusflag & 0xc30) == 0x410, "RSQRT 0/0: Q saturated, I and sticky I");

	/* D and I set their sticky copies (bits 11, 10) with them; an
	 * exponent-0 divisor is a zero divide; RSQRT of a negative is I */
	set_vf(13, 0x3f800000, 0, 0, 0);
	set_vf(14, 0x00000001, 0xc0800000, 0, 0);
	vu->statusflag = 0;
	lower(LOWER | OP_DIV | FT(14) | FS(13));
	check((vu->statusflag & 0xc30) == 0x820 && vu->q.UL == 0x7fffffff, "DIV by a denormal: D and sticky D, Q saturated");
	vu->statusflag = 0;
	lower(LOWER | OP_RSQRT | (1u << 23) | FT(14) | FS(13));
	check((vu->statusflag & 0xc30) == 0x410, "RSQRT of a negative root: I and sticky I");
	vu->statusflag = 0;
	lower(LOWER | OP_SQRT | (1u << 23) | FT(14));
	check((vu->statusflag & 0xc30) == 0x410, "SQRT of a negative: I and sticky I");

	/* RSQRT of -0 under a nonzero numerator: the negative root's I and
	 * the zero divide's D both (PCSX2/pcsx2 1dff55d; was D alone);
	 * -0 under zero is 0/0, I alone */
	set_vf(14, 0x80000000, 0, 0, 0);
	vu->statusflag = 0;
	lower(LOWER | OP_RSQRT | FT(14) | FS(13));
	check((vu->statusflag & 0xc30) == 0xc30 && vu->q.UL == 0x7fffffff, "RSQRT of -0: I and D with their sticky copies, Q saturated");
	set_vf(12, 0, 0, 0, 0);
	vu->statusflag = 0;
	lower(LOWER | OP_RSQRT | FT(14) | FS(12));
	check((vu->statusflag & 0xc30) == 0x410, "RSQRT -0/0: I alone");

	/* COP2 VDIV keeps a sticky D/I an earlier divide left */
	vu->VI[REG_STATUS_FLAG].UL = 0x800;
	set_vf(14, 0x3f800000, 0, 0, 0);
	cpuRegs.code = LOWER | OP_DIV | FT(14) | FS(13);
	VDIV();
	check(vu->VI[REG_STATUS_FLAG].UL == 0x800, "VDIV keeps sticky D");

	/* OPMULA writes xyz: w's MAC bits clear, not left from the last op */
	set_vf(13, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000);
	vu->macflag = 0x1111;
	upper(OP_OPMULA | DEST(14) | FT(13) | FS(13));
	check((vu->macflag & 0x1111) == 0, "OPMULA clears w's MAC bits");

	/* XITOP on VU0 reads 8 bits of VIF0's ITOP */
	vif0Regs.itop = 0x3ff;
	lower(LOWER | OP_XITOP | FT(4));
	check(vu->VI[4].UL == 0xff, "XITOP on VU0 keeps 8 bits");

	printf(failures ? "vuops: %d failure(s)\n" : "vuops: ok\n", failures);
	return failures != 0;
}
