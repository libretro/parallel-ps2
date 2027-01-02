/* microVU (x86, or arm64 through a64.c) against the VU interpreter, VU1
 * and VU0, op by op: each case is one
 * instruction in a VU1 program on random state, run through both from
 * the same start, and every architectural register, the flags and VU
 * memory compared after.
 *
 * The ops that are to match bit for bit: integer, move, logic, flag,
 * load/store, the R ops, FTOI/ITOF, ABS, CLIP, MAX/MINI; and, under
 * exact mul/div and accurate add/sub, every float op -- add/sub, the
 * multiplies, the fused and ACC forms, OPMULA/OPMSUB, DIV/SQRT/RSQRT --
 * with the flags each reads in the program (the recompiler computes
 * flags only where something reads them). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "Common.h"
#include "Config.h"
#include "VU.h"
#include "VUmicro.h"

extern const struct VUmicroCpu vucpu_rec_vu0;
extern const struct VUmicroCpu vucpu_interp_vu0;
extern const struct VUmicroCpu vucpu_rec_vu1;
extern const struct VUmicroCpu vucpu_interp_vu1;

/* The unit under test. VU0 has 4 KB of data memory, which an address
 * wraps in, and sees VU1's VF and VI registers at 0x4000 (GET_VU_MEM,
 * VUops.c): a VU0 load or store there reads or writes VU1's, so VU1's
 * registers are seeded and compared too. */
static int vudiff_unit;
static const struct VUmicroCpu* vudiff_rec;
static const struct VUmicroCpu* vudiff_interp;
static u32 vudiff_msize;

#define UNOP 0x000002FFu
#define LNOP 0x8000033Cu
#define EBIT 0x40000000u

enum vudiff_form
{
	VUDIFF_UPPER,   /* dest ft fs fd, all VF */
	VUDIFF_UPPER_BC,/* as UPPER */
	VUDIFF_LOWER_VF,/* dest ft fs (VF), lower */
	VUDIFF_LOWER_VI,/* it is id (VI) */
	VUDIFF_LOWER_IMM5,
	VUDIFF_LOWER_IMM15,
	VUDIFF_LOWER_IMM11,
	VUDIFF_LOWER_IMM24,
	VUDIFF_LOWER_MEM, /* dest it/ft is imm11 */
	VUDIFF_LOWER_ILW, /* one dest field: ILW reads one word, more is undefined */
	VUDIFF_LOWER_EFU  /* fs (fsf / dest), result in P: VU1 only, read back through WAITP + MFP */
};

struct vudiff_op
{
	const char* name;
	u32 code;
	int form;
	int fp; /* float arithmetic: exact with the accuracy options */
	int efuhold; /* EFU: held under the accuracy options (1), on the defaults' normal range (2) */
};

static const struct vudiff_op vudiff_ops[] = {
	{ "ABS",    0x000001FDu, VUDIFF_UPPER },
	{ "CLIP",   0x000001FFu, VUDIFF_UPPER },
	{ "FTOI0",  0x0000017Cu, VUDIFF_UPPER },
	{ "FTOI4",  0x0000017Du, VUDIFF_UPPER },
	{ "FTOI12", 0x0000017Eu, VUDIFF_UPPER },
	{ "FTOI15", 0x0000017Fu, VUDIFF_UPPER },
	{ "ITOF0",  0x0000013Cu, VUDIFF_UPPER },
	{ "ITOF4",  0x0000013Du, VUDIFF_UPPER },
	{ "ITOF12", 0x0000013Eu, VUDIFF_UPPER },
	{ "ITOF15", 0x0000013Fu, VUDIFF_UPPER },
	{ "MAX",    0x0000002Bu, VUDIFF_UPPER },
	{ "MINI",   0x0000002Fu, VUDIFF_UPPER },
	{ "MAXx",   0x00000010u, VUDIFF_UPPER_BC },
	{ "MAXw",   0x00000013u, VUDIFF_UPPER_BC },
	{ "MINIy",  0x00000015u, VUDIFF_UPPER_BC },
	{ "MAXi",   0x0000001Du, VUDIFF_UPPER },
	{ "MINIi",  0x0000001Fu, VUDIFF_UPPER },
	{ "IADD",   0x80000030u, VUDIFF_LOWER_VI },
	{ "ISUB",   0x80000031u, VUDIFF_LOWER_VI },
	{ "IAND",   0x80000034u, VUDIFF_LOWER_VI },
	{ "IOR",    0x80000035u, VUDIFF_LOWER_VI },
	{ "IADDI",  0x80000032u, VUDIFF_LOWER_IMM5 },
	{ "IADDIU", 0x10000000u, VUDIFF_LOWER_IMM15 },
	{ "ISUBIU", 0x12000000u, VUDIFF_LOWER_IMM15 },
	{ "MOVE",   0x8000033Cu, VUDIFF_LOWER_VF },
	{ "MR32",   0x8000033Du, VUDIFF_LOWER_VF },
	{ "MFIR",   0x800003FDu, VUDIFF_LOWER_VF },
	{ "MTIR",   0x800003FCu, VUDIFF_LOWER_VF },
	{ "RGET",   0x8000043Du, VUDIFF_LOWER_VF },
	{ "RNEXT",  0x8000043Cu, VUDIFF_LOWER_VF },
	{ "RINIT",  0x8000043Eu, VUDIFF_LOWER_VF },
	{ "RXOR",   0x8000043Fu, VUDIFF_LOWER_VF },
	{ "FCSET",  0x22000000u, VUDIFF_LOWER_IMM24 },
	{ "FCEQ",   0x20000000u, VUDIFF_LOWER_IMM24 },
	{ "FCAND",  0x24000000u, VUDIFF_LOWER_IMM24 },
	{ "FCOR",   0x26000000u, VUDIFF_LOWER_IMM24 },
	{ "FCGET",  0x38000000u, VUDIFF_LOWER_VI },
	{ "FSSET",  0x2A000000u, VUDIFF_LOWER_IMM11 },
	{ "FSEQ",   0x28000000u, VUDIFF_LOWER_IMM11 },
	{ "FSAND",  0x2C000000u, VUDIFF_LOWER_IMM11 },
	{ "FSOR",   0x2E000000u, VUDIFF_LOWER_IMM11 },
	{ "FMEQ",   0x30000000u, VUDIFF_LOWER_VI },
	{ "FMAND",  0x34000000u, VUDIFF_LOWER_VI },
	{ "FMOR",   0x36000000u, VUDIFF_LOWER_VI },
	{ "LQ",     0x00000000u, VUDIFF_LOWER_MEM },
	{ "SQ",     0x02000000u, VUDIFF_LOWER_MEM },
	{ "ILW",    0x08000000u, VUDIFF_LOWER_ILW },
	{ "ISW",    0x0A000000u, VUDIFF_LOWER_MEM },
	{ "LQI",    0x8000037Cu, VUDIFF_LOWER_VF },
	{ "SQI",    0x8000037Du, VUDIFF_LOWER_VF },
	{ "LQD",    0x8000037Eu, VUDIFF_LOWER_VF },
	{ "SQD",    0x8000037Fu, VUDIFF_LOWER_VF },
	{ "ILWR",   0x800003FEu, VUDIFF_LOWER_ILW },
	{ "ISWR",   0x800003FFu, VUDIFF_LOWER_VF },
	{ "ADD",    0x00000028u, VUDIFF_UPPER, 1 },
	{ "SUB",    0x0000002Cu, VUDIFF_UPPER, 1 },
	{ "MUL",    0x0000002Au, VUDIFF_UPPER, 1 },
	{ "MADD",   0x00000029u, VUDIFF_UPPER, 1 },
	{ "MSUB",   0x0000002Du, VUDIFF_UPPER, 1 },
	{ "OPMSUB", 0x0000002Eu, VUDIFF_UPPER, 1 },
	{ "ADDx",   0x00000000u, VUDIFF_UPPER_BC, 1 },
	{ "SUBy",   0x00000005u, VUDIFF_UPPER_BC, 1 },
	{ "MADDz",  0x0000000Au, VUDIFF_UPPER_BC, 1 },
	{ "MULw",   0x0000001Bu, VUDIFF_UPPER_BC, 1 },
	{ "ADDq",   0x00000020u, VUDIFF_UPPER, 1 },
	{ "ADDi",   0x00000022u, VUDIFF_UPPER, 1 },
	{ "MULq",   0x0000001Cu, VUDIFF_UPPER, 1 },
	{ "MULi",   0x0000001Eu, VUDIFF_UPPER, 1 },
	{ "MADDi",  0x00000023u, VUDIFF_UPPER, 1 },
	{ "ADDA",   0x000002BCu, VUDIFF_UPPER, 1 },
	{ "SUBA",   0x000002FCu, VUDIFF_UPPER, 1 },
	{ "MADDA",  0x000002BDu, VUDIFF_UPPER, 1 },
	{ "MSUBA",  0x000002FDu, VUDIFF_UPPER, 1 },
	{ "MULA",   0x000002BEu, VUDIFF_UPPER, 1 },
	{ "OPMULA", 0x000002FEu, VUDIFF_UPPER, 1 },
	{ "ADDAx",  0x0000003Cu, VUDIFF_UPPER, 1 },
	{ "MULAx",  0x000001BCu, VUDIFF_UPPER, 1 },
	{ "MADDAy", 0x000000BDu, VUDIFF_UPPER, 1 },
	{ "MSUBAy", 0x000000FDu, VUDIFF_UPPER, 1 },
	{ "MSUBAw", 0x000000FFu, VUDIFF_UPPER, 1 },
	{ "MADDAi", 0x0000023Fu, VUDIFF_UPPER, 1 },
	{ "MSUBAi", 0x0000027Fu, VUDIFF_UPPER, 1 },
	{ "MADDAq", 0x0000023Du, VUDIFF_UPPER, 1 },
	{ "MSUBAq", 0x0000027Du, VUDIFF_UPPER, 1 },
	{ "ADDAi",  0x0000023Eu, VUDIFF_UPPER, 1 },
	{ "MULAq",  0x000001FCu, VUDIFF_UPPER, 1 },
	/* The rest of the broadcast, Q, I and ACC forms: each lane and each
	 * of Q and I takes its own path through the recompilers. Upper
	 * opcodes are code & 0x3f; the ACC forms (0x3c-0x3f) are chosen by
	 * code & 3 (the lane: x y z w) and (code >> 6) & 0x1f. */
	{ "ADDy",   0x00000001u, VUDIFF_UPPER_BC, 1 },
	{ "ADDz",   0x00000002u, VUDIFF_UPPER_BC, 1 },
	{ "ADDw",   0x00000003u, VUDIFF_UPPER_BC, 1 },
	{ "SUBx",   0x00000004u, VUDIFF_UPPER_BC, 1 },
	{ "SUBz",   0x00000006u, VUDIFF_UPPER_BC, 1 },
	{ "SUBw",   0x00000007u, VUDIFF_UPPER_BC, 1 },
	{ "MADDx",  0x00000008u, VUDIFF_UPPER_BC, 1 },
	{ "MADDy",  0x00000009u, VUDIFF_UPPER_BC, 1 },
	{ "MADDw",  0x0000000Bu, VUDIFF_UPPER_BC, 1 },
	{ "MSUBx",  0x0000000Cu, VUDIFF_UPPER_BC, 1 },
	{ "MSUBy",  0x0000000Du, VUDIFF_UPPER_BC, 1 },
	{ "MSUBz",  0x0000000Eu, VUDIFF_UPPER_BC, 1 },
	{ "MSUBw",  0x0000000Fu, VUDIFF_UPPER_BC, 1 },
	{ "MULx",   0x00000018u, VUDIFF_UPPER_BC, 1 },
	{ "MULy",   0x00000019u, VUDIFF_UPPER_BC, 1 },
	{ "MULz",   0x0000001Au, VUDIFF_UPPER_BC, 1 },
	{ "MADDq",  0x00000021u, VUDIFF_UPPER, 1 },
	{ "SUBq",   0x00000024u, VUDIFF_UPPER, 1 },
	{ "MSUBq",  0x00000025u, VUDIFF_UPPER, 1 },
	{ "SUBi",   0x00000026u, VUDIFF_UPPER, 1 },
	{ "MSUBi",  0x00000027u, VUDIFF_UPPER, 1 },
	{ "ADDAy",  0x0000003Du, VUDIFF_UPPER, 1 },
	{ "ADDAz",  0x0000003Eu, VUDIFF_UPPER, 1 },
	{ "ADDAw",  0x0000003Fu, VUDIFF_UPPER, 1 },
	{ "SUBAx",  0x0000007Cu, VUDIFF_UPPER, 1 },
	{ "SUBAy",  0x0000007Du, VUDIFF_UPPER, 1 },
	{ "SUBAz",  0x0000007Eu, VUDIFF_UPPER, 1 },
	{ "SUBAw",  0x0000007Fu, VUDIFF_UPPER, 1 },
	{ "MADDAx", 0x000000BCu, VUDIFF_UPPER, 1 },
	{ "MADDAz", 0x000000BEu, VUDIFF_UPPER, 1 },
	{ "MADDAw", 0x000000BFu, VUDIFF_UPPER, 1 },
	{ "MSUBAx", 0x000000FCu, VUDIFF_UPPER, 1 },
	{ "MSUBAz", 0x000000FEu, VUDIFF_UPPER, 1 },
	{ "MULAy",  0x000001BDu, VUDIFF_UPPER, 1 },
	{ "MULAz",  0x000001BEu, VUDIFF_UPPER, 1 },
	{ "MULAw",  0x000001BFu, VUDIFF_UPPER, 1 },
	{ "MULAi",  0x000001FEu, VUDIFF_UPPER, 1 },
	{ "ADDAq",  0x0000023Cu, VUDIFF_UPPER, 1 },
	{ "SUBAq",  0x0000027Cu, VUDIFF_UPPER, 1 },
	{ "SUBAi",  0x0000027Eu, VUDIFF_UPPER, 1 },
	{ "MAXy",   0x00000011u, VUDIFF_UPPER_BC },
	{ "MAXz",   0x00000012u, VUDIFF_UPPER_BC },
	{ "MINIx",  0x00000014u, VUDIFF_UPPER_BC },
	{ "MINIz",  0x00000016u, VUDIFF_UPPER_BC },
	{ "MINIw",  0x00000017u, VUDIFF_UPPER_BC },
	{ "DIV",    0x800003BCu, VUDIFF_LOWER_VF, 1 },
	{ "SQRT",   0x800003BDu, VUDIFF_LOWER_VF, 1 },
	{ "RSQRT",  0x800003BEu, VUDIFF_LOWER_VF, 1 },
	{ "ESADD",  0x8000073Cu, VUDIFF_LOWER_EFU, 1 , 3 },
	{ "ERSADD", 0x8000073Du, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "ELENG",  0x8000073Eu, VUDIFF_LOWER_EFU, 1 , 3 },
	{ "ERLENG", 0x8000073Fu, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "EATANxy",0x8000077Cu, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "EATANxz",0x8000077Du, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "ESUM",   0x8000077Eu, VUDIFF_LOWER_EFU, 1 , 3 },
	{ "ESQRT",  0x800007BCu, VUDIFF_LOWER_EFU, 1 , 3 },
	{ "ERSQRT", 0x800007BDu, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "ERCPR",  0x800007BEu, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "ESIN",   0x800007FCu, VUDIFF_LOWER_EFU, 1 , 0 },
	{ "EATAN",  0x800007FDu, VUDIFF_LOWER_EFU, 1 , 1 },
	{ "EEXP",   0x800007FEu, VUDIFF_LOWER_EFU, 1 , 2 },
	{ "MFP",    0x8000067Cu, VUDIFF_LOWER_EFU, 0, 3 },
	{ "WAITP",  0x800007BFu, VUDIFF_LOWER_EFU, 0, 3 },
};

static u32 vudiff_rng = 0x9e3779b9u;
static u32 vudiff_rnd(void)
{
	vudiff_rng ^= vudiff_rng << 13;
	vudiff_rng ^= vudiff_rng >> 17;
	vudiff_rng ^= vudiff_rng << 5;
	return vudiff_rng;
}

/* fp == 2: the default (host float) recompiler on the range it is
 * built for -- no denormal, no exponent 255, and exponents that keep
 * every product and sum clear of overflow and underflow. There the
 * host's rounding is allowed a last-bit difference, and nothing else. */
static int vudiff_normal;

/* A float with its edges: zero, denormal, ones, large, exponent 255. */
static u32 vudiff_float(void)
{
	const u32 sign = vudiff_rnd() & 0x80000000u;
	if (vudiff_normal)
	{
		switch (vudiff_rnd() & 7)
		{
			case 0: return sign;
			case 1: return sign | 0x3f800000u;
			default: return sign | ((0x60u + (vudiff_rnd() % 0x40u)) << 23) | (vudiff_rnd() & 0x007fffffu);
		}
	}
	switch (vudiff_rnd() & 7)
	{
		case 0: return sign;
		case 1: return sign | (vudiff_rnd() & 0x007fffffu);
		/* exponent 255, a quarter of them the largest magnitude, which
		 * an exact product can be without overflowing */
		case 2: return sign | 0x7f800000u | ((vudiff_rnd() & 3) ? (vudiff_rnd() & 0x007fffffu) : 0x007fffffu);
		case 3: return sign | 0x3f800000u;
		case 4: return vudiff_rnd(); /* any bits, integers for ITOF */
		default: return sign | ((0x60u + (vudiff_rnd() % 0x40u)) << 23) | (vudiff_rnd() & 0x007fffffu);
	}
}

static u32 vudiff_encode(const struct vudiff_op* op)
{
	const u32 dest = (1 + vudiff_rnd() % 15) << 21;
	const u32 ft = (vudiff_rnd() & 31) << 16;
	const u32 fs = (vudiff_rnd() & 31) << 11;
	const u32 fd = (vudiff_rnd() & 31) << 6;
	switch (op->form)
	{
		case VUDIFF_UPPER:
		case VUDIFF_UPPER_BC:
			/* OPMULA/OPMSUB are xyz by encoding */
			if ((op->code & 0x7ff) == 0x2FE || (op->code & 0x3f) == 0x2E)
				return op->code | (14u << 21) | ft | fs | ((op->code & 0x3f) == 0x2E ? fd : 0);
			return op->code | dest | ft | fs | (op->code >= 0x3c && (op->code & 0x3c) == 0x3c ? 0 : fd);
		case VUDIFF_LOWER_VF:
			/* MOVE/MR32/... keep their T3 bits; fsf/ftf ride in dest */
			return op->code | dest | ft | fs;
		case VUDIFF_LOWER_VI:
			return op->code | ft | fs | ((op->code & 0x80000000u) ? fd : 0);
		case VUDIFF_LOWER_IMM5:
			return op->code | ft | fs | fd;
		case VUDIFF_LOWER_IMM15:
			return op->code | ft | fs | (vudiff_rnd() & 0x7ff) | ((vudiff_rnd() & 0xf) << 21);
		case VUDIFF_LOWER_IMM11:
			return op->code | ft | (vudiff_rnd() & 0x7ff) | (vudiff_rnd() & 0x00200000u);
		case VUDIFF_LOWER_IMM24:
			return op->code | (vudiff_rnd() & 0x00ffffffu);
		case VUDIFF_LOWER_EFU:
			return op->code | dest | fs;
		case VUDIFF_LOWER_ILW:
			return op->code | ((8u >> (vudiff_rnd() & 3)) << 21) | ft | fs | ((op->code & 0x80000000u) ? 0 : (vudiff_rnd() & 0x7ff));
		default: /* MEM */
			return op->code | dest | ft | fs | (vudiff_rnd() & 0x7ff);
	}
}

static PCSX2_ALIGN(16) VURegs vudiff_start;
static PCSX2_ALIGN(16) u8 vudiff_mem0[0x4000];
/* One VU1 memory for both: the recompiler bakes its address into blocks */
static PCSX2_ALIGN(16) u8 vudiff_mem[0x4000];
static PCSX2_ALIGN(16) u8 vudiff_memA[0x4000];
static PCSX2_ALIGN(16) u8 vudiff_memB[0x4000];
static PCSX2_ALIGN(16) u8 vudiff_micro[0x4000];
static PCSX2_ALIGN(16) VURegs vudiff_after[2];
/* VU0's view of VU1: its VF and VI, before and after each engine */
static PCSX2_ALIGN(16) u8 vudiff_peer0[0x400];
static PCSX2_ALIGN(16) u8 vudiff_peer[2][0x400];

static void vudiff_exec(const struct VUmicroCpu* cpu, u8* mem, u8* peer)
{
	VURegs* vu = &vuRegs[vudiff_unit];
	memcpy(vu, &vudiff_start, sizeof(*vu));
	memcpy(vudiff_mem, vudiff_mem0, sizeof(vudiff_mem0));
	if (!vudiff_unit)
		memcpy(vuRegs[1].VF, vudiff_peer0, sizeof(vudiff_peer0));
	vu->Mem = vudiff_mem;
	vu->Micro = vudiff_micro;
	vuRegs[0].VI[REG_VPU_STAT].UL = vudiff_unit ? 0x100 : 0x1;
	vu->VI[REG_TPC].UL = 0;
	cpu->Reset();
	if (cpu == vudiff_rec)
	{
		/* The dispatcher loads VU1's MXCSR only where it differs from the
		 * EE's, which the EE context has live; outside it, set it here
		 * as ps2_audit_vu_exec does. */
		const u64 host = emu_fpcr_set_vu(vudiff_unit);
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
		{
			/* Every add/sub path must write the overflow-event spill its
			 * flag block reads: poison it, so a stale read shows. */
			extern u32 s_vuAddSubOvfEvent[4];
			memset(s_vuAddSubOvfEvent, 0xff, 16);
		}
#endif
		cpu->Execute(1000);
		emu_fpcr_restore(host);
		vu->q.UL = vu->VI[REG_Q].UL;
		vu->p.UL = vu->VI[REG_P].UL;
	}
	else
		cpu->Execute(1000);
	memcpy(mem, vudiff_mem, sizeof(vudiff_mem));
	if (!vudiff_unit)
		memcpy(peer, vuRegs[1].VF, sizeof(vudiff_peer0));
}

/* Bit for bit. On the normal range the host's rounding is allowed:
 * a last-bit difference of the same sign; and for the fused ops, whose
 * product the host rounds before the add, any difference of the same
 * sign (cancellation magnifies that one rounding). The VU's exponent-255
 * saturation read as FLT_MAX is the default recompiler's design too. */
static int vudiff_fused;
static u32 vudiff_ulps; /* 1; RSQRT 2: the host divides by its own rounded root */
static int vudiff_lane_ok(u32 x, u32 y)
{
	if (x == y)
		return 1;
	if (!vudiff_normal || ((x ^ y) & 0x80000000u))
		return 0;
	if ((x > y ? x - y : y - x) <= vudiff_ulps || vudiff_fused)
		return 1;
	return ((x | y) & 0x7fffffffu) == 0x7fffffffu && ((x ^ y) & 0x7fffffffu) == 0x00800000u;
}
static int vudiff_same(const VECTOR* a, const VECTOR* b)
{
	int i;
	for (i = 0; i < 4; i++)
		if (!vudiff_lane_ok(a->UL[i], b->UL[i]))
			return 0;
	return 1;
}

static const char* vudiff_regname(int i, char* buf)
{
	sprintf(buf, "VI%d", i);
	return buf;
}

/* A random start: registers, flags in both engines' forms, memory */
static void vudiff_seed(int unit)
{
	int i, r;
	memset(&vudiff_start, 0, sizeof(vudiff_start));
	for (r = 1; r < 32; r++)
		for (i = 0; i < 4; i++)
			vudiff_start.VF[r].UL[i] = vudiff_float();
	vudiff_start.VF[0].UL[3] = 0x3f800000u;
	for (i = 0; i < 4; i++)
	{
		/* ACC only ever holds FMAC results, which flush: no
		 * denormal (a held one would read as zero on the host) */
		vudiff_start.ACC.UL[i] = vudiff_float();
		if (!(vudiff_start.ACC.UL[i] & 0x7f800000u))
			vudiff_start.ACC.UL[i] &= 0x80000000u;
	}
	for (r = 1; r < 16; r++)
		vudiff_start.VI[r].UL = vudiff_rnd() & 0xffff;
	vudiff_start.VI[14].UL = 0xffff; /* the FMAND mask */
	vudiff_start.VI[REG_R].UL = 0x3f800000u | (vudiff_rnd() & 0x7fffff);
	vudiff_start.VI[REG_I].UL = vudiff_float();
	vudiff_start.VI[REG_Q].UL = vudiff_float();
	/* Any STATUS, a flag set with its sticky copy clear included,
	 * which FSSET can leave: an op that sets no flags (ABS, MAX,
	 * MINI, the conversions) copies none to the sticky ones, in the
	 * interpreter (PCSX2/pcsx2 d015b27) as in the recompiler. */
	vudiff_start.VI[REG_STATUS_FLAG].UL = vudiff_rnd() & 0xfff;
	vudiff_start.VI[REG_CLIP_FLAG].UL = vudiff_rnd() & 0xffffff;
	/* on the normal range nothing has overflowed: no O going
	 * into MADDA/MSUBA's hold, which only the accuracy options
	 * model */
	vudiff_start.VI[REG_MAC_FLAG].UL = vudiff_rnd() & (vudiff_normal ? 0x0fff : 0xffff);
	if (vudiff_normal)
		vudiff_start.VI[REG_STATUS_FLAG].UL &= ~0x208u;
	/* Seeded as ps2_audit_vu_exec (VUmicro.c) does: the
	 * recompiler's status instances hold its internal layout
	 * (mVUallocSFLAGd's mapping), the interpreter reads its
	 * flag latches and q/p, the recompiler VI[REG_Q]/VI[REG_P]. */
	{
		const u32 sf = vudiff_start.VI[REG_STATUS_FLAG].UL;
		const u32 inst = ((sf >> 3) & 0x18) | ((sf << 11) & 0x1800) | ((sf << 14) & 0x3CF0000);
		for (i = 0; i < 4; i++)
		{
			vudiff_start.micro_statusflags[i] = inst;
			vudiff_start.micro_macflags[i] = vudiff_start.VI[REG_MAC_FLAG].UL;
			vudiff_start.micro_clipflags[i] = vudiff_start.VI[REG_CLIP_FLAG].UL;
		}
	}
	vudiff_start.statusflag = vudiff_start.VI[REG_STATUS_FLAG].UL;
	vudiff_start.macflag = vudiff_start.VI[REG_MAC_FLAG].UL;
	vudiff_start.clipflag = vudiff_start.VI[REG_CLIP_FLAG].UL;
	vudiff_start.q.UL = vudiff_start.VI[REG_Q].UL;
	vudiff_start.p.UL = vudiff_float();
	vudiff_start.VI[REG_P].UL = vudiff_start.p.UL;
	vudiff_start.pending_q = vudiff_start.q.UL;
	vudiff_start.pending_p = vudiff_start.p.UL;
	for (i = 0; i < (int)(sizeof(vudiff_mem0) / 4); i++)
		((u32*)vudiff_mem0)[i] = vudiff_float();
	if (!unit)
	{
		for (i = 0; i < 0x200 / 4; i++)
			((u32*)vudiff_peer0)[i] = vudiff_float();
		for (i = 0x200 / 4; i < 0x400 / 4; i++)
			((u32*)vudiff_peer0)[i] = vudiff_rnd() & 0xffff;
	}
}

/* Both engines' results; 0 when they agree, else 1 with what in what.
 * fp: flags compared through the reads the program made (VI12/VI13),
 * not what an E-bit leaves in MAC/STATUS/CLIP. */
static int vudiff_compare(int unit, int fp, char* what)
{
	int i, r, diff = 0;
	char nb[16];
	for (r = 0; r < 32 && !diff; r++)
		if (!vudiff_same(&vudiff_after[0].VF[r], &vudiff_after[1].VF[r]))
		{
			diff = 1;
			sprintf(what, "VF%d %08x %08x %08x %08x vs %08x %08x %08x %08x", r,
				vudiff_after[0].VF[r].UL[0], vudiff_after[0].VF[r].UL[1], vudiff_after[0].VF[r].UL[2], vudiff_after[0].VF[r].UL[3],
				vudiff_after[1].VF[r].UL[0], vudiff_after[1].VF[r].UL[1], vudiff_after[1].VF[r].UL[2], vudiff_after[1].VF[r].UL[3]);
		}
	if (!diff && !vudiff_same(&vudiff_after[0].ACC, &vudiff_after[1].ACC))
	{
		diff = 1;
		sprintf(what, "ACC %08x %08x %08x %08x vs %08x %08x %08x %08x",
			vudiff_after[0].ACC.UL[0], vudiff_after[0].ACC.UL[1], vudiff_after[0].ACC.UL[2], vudiff_after[0].ACC.UL[3],
			vudiff_after[1].ACC.UL[0], vudiff_after[1].ACC.UL[1], vudiff_after[1].ACC.UL[2], vudiff_after[1].ACC.UL[3]);
	}
	for (r = 0; r < 16 && !diff; r++)
		if ((vudiff_after[0].VI[r].UL & 0xffff) != (vudiff_after[1].VI[r].UL & 0xffff))
		{
			diff = 1;
			sprintf(what, "%s %04x vs %04x", vudiff_regname(r, nb),
				vudiff_after[0].VI[r].UL & 0xffff, vudiff_after[1].VI[r].UL & 0xffff);
		}
	{
		static const int regs[] = { REG_R, REG_I, REG_Q, REG_STATUS_FLAG, REG_MAC_FLAG, REG_CLIP_FLAG };
		static const char* names[] = { "R", "I", "Q", "STATUS", "MAC", "CLIP" };
		vudiff_after[0].VI[REG_Q].UL = vudiff_after[0].q.UL;
		vudiff_after[1].VI[REG_Q].UL = vudiff_after[1].q.UL;
		for (i = 0; i < (fp ? 3 : 6) && !diff; i++)
			if (vudiff_after[0].VI[regs[i]].UL != vudiff_after[1].VI[regs[i]].UL
				&& !(regs[i] == REG_Q && vudiff_normal && !vudiff_fused
					&& vudiff_lane_ok(vudiff_after[0].VI[regs[i]].UL, vudiff_after[1].VI[regs[i]].UL)))
			{
				diff = 1;
				sprintf(what, "%s %08x vs %08x", names[i],
					vudiff_after[0].VI[regs[i]].UL, vudiff_after[1].VI[regs[i]].UL);
			}
	}
	if (!diff && memcmp(vudiff_memA, vudiff_memB, vudiff_msize))
	{
		for (i = 0; i < (int)(vudiff_msize / 4); i++)
			if (((u32*)vudiff_memA)[i] != ((u32*)vudiff_memB)[i])
				break;
		diff = 1;
		sprintf(what, "mem[%x] %08x vs %08x", i * 4, ((u32*)vudiff_memA)[i], ((u32*)vudiff_memB)[i]);
	}
	if (!diff && !unit && memcmp(vudiff_peer[0], vudiff_peer[1], sizeof(vudiff_peer0)))
	{
		for (i = 0; i < 0x400 / 4; i++)
			if (((u32*)vudiff_peer[0])[i] != ((u32*)vudiff_peer[1])[i])
				break;
		diff = 1;
		sprintf(what, "VU1 reg window [%x] %08x vs %08x", i * 4, ((u32*)vudiff_peer[0])[i], ((u32*)vudiff_peer[1])[i]);
	}
	return diff;
}

/* Returns the number of cases that differed; prints the first few. */
int vudiff_run(int unit, int trials, int verbose, int fp);
int vudiff_run(int unit, int trials, int verbose, int fp)
{
	int o, t, total = 0;
	const int nops = (int)(sizeof(vudiff_ops) / sizeof(vudiff_ops[0]));

	vudiff_unit = unit;
	vudiff_rec = unit ? &vucpu_rec_vu1 : &vucpu_rec_vu0;
	vudiff_interp = unit ? &vucpu_interp_vu1 : &vucpu_interp_vu0;
	vudiff_msize = unit ? 0x4000 : 0x1000;
	vuRegs[unit].Mem = vudiff_mem;
	vuRegs[unit].Micro = vudiff_micro;
	vudiff_rec->Reset(); /* programs compiled against the earlier memory go */
	vudiff_normal = (fp == 2);

	for (o = 0; o < nops; o++)
	{
		const struct vudiff_op* op = &vudiff_ops[o];
		int bad = 0;
		if (op->fp != (fp != 0))
			continue;
		if (op->form == VUDIFF_LOWER_EFU && !unit)
			continue; /* VU0 has no EFU */
		vudiff_ulps = strcmp(op->name, "RSQRT") ? 1 : 2;
		vudiff_fused = !strncmp(op->name, "MADD", 4) || !strncmp(op->name, "MSUB", 4) || !strcmp(op->name, "OPMSUB");
		for (t = 0; t < trials; t++)
		{
			u32* m = (u32*)vudiff_micro;
			const u32 code = vudiff_encode(op);
			int i, diff = 0;
			char what[160] = "";

			vudiff_seed(unit);

			memset(vudiff_micro, 0, sizeof(vudiff_micro));
			for (i = 0; i < 16; i++)
			{
				m[i * 2] = LNOP;
				m[i * 2 + 1] = UNOP;
			}
			if (code & 0x80000000u && op->form != VUDIFF_UPPER && op->form != VUDIFF_UPPER_BC)
				m[0] = code;
			else if (op->form == VUDIFF_UPPER || op->form == VUDIFF_UPPER_BC)
				m[1] = code;
			else
				m[0] = code;
			if (op->fp)
			{
				/* The recompiler computes flags only where they are read:
				 * read them four cycles on, into VI13 and VI12, and compare
				 * those rather than what an E-bit leaves in the registers. */
				m[8] = 0x34000000u | (13u << 16) | (14u << 11);         /* FMAND vi13, vi14 */
				m[10] = 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21); /* FSAND vi12, 0xfff */
			}
			if (op->form == VUDIFF_LOWER_EFU)
			{
				/* P lands after WAITP; MFP brings it into vf30 */
				m[2] = 0x800007BFu;                                     /* WAITP */
				m[4] = 0x8000067Cu | (0xFu << 21) | (30u << 16);        /* MFP.xyzw vf30, P */
			}
			if (op->fp && (code & 0x800007FCu) == 0x800003BCu)
			{
				/* DIV/SQRT/RSQRT: D and I land with Q, which WAITQ waits
				 * for; the status read straight after must see them */
				m[2] = 0x800003BFu;                                     /* WAITQ */
				m[4] = m[10];                                           /* FSAND vi12 */
				m[8] = LNOP;
				m[10] = LNOP;
			}
			m[13] |= EBIT; /* pair 6, after the pipelines drain */

			vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
			memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
			vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
			memcpy(&vudiff_after[1], &vuRegs[unit], sizeof(vuRegs[unit]));

			diff = vudiff_compare(unit, op->fp, what);
			if (diff)
			{
				if (bad < verbose)
					printf("  %-7s %08x: interp vs rec: %s  fs=%08x ft=%08x st0=%03x | VFfs %08x %08x %08x %08x\n", op->name, code, what, vudiff_start.VF[(code>>11)&31].UL[(code>>21)&3], vudiff_start.VF[(code>>16)&31].UL[(code>>23)&3], vudiff_start.VI[REG_STATUS_FLAG].UL,
						vudiff_start.VF[(code>>11)&31].UL[0], vudiff_start.VF[(code>>11)&31].UL[1], vudiff_start.VF[(code>>11)&31].UL[2], vudiff_start.VF[(code>>11)&31].UL[3]);
				bad++;
			}
		}
		if (op->form == VUDIFF_LOWER_EFU && !(op->efuhold & (fp == 2 ? 2 : 1)))
		{
			/* the EFU's curve fits: both engines approximate the console
			 * differently (vudiff_efu_console scores them); reported */
			printf("%s: %-7s %d of %d differ (EFU, reported)\n", bad ? "note" : "ok  ", op->name, bad, trials);
			continue;
		}
		printf("%s: %-7s %d of %d differ\n", bad ? "DIFF" : "ok  ", op->name, bad, trials);
		total += bad;
	}
	return total;
}

/* A MAC read (FMEQ/FMAND/FMOR) before the program's first MAC write is
 * out reads that write in microVU (the note at the end): a program the
 * sequences keep clear of. 1 when m holds none. */
#define VUDIFF_IBIT 0x80000000u

/* B, BAL and the six conditional branches: lower opcodes (code >> 25) */
static const u32 vudiff_branch_ops[8] = { 0x20, 0x21, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F };

static int vudiff_is_branch(const u32* m, int i)
{
	const u32 lo = m[i * 2];
	return !(m[i * 2 + 1] & VUDIFF_IBIT) && !(lo & 0x80000000u) && (lo >> 25) >= 0x20 && (lo >> 25) <= 0x2F;
}

static int vudiff_seq_valid(const u32* m, const int* fmac, int n)
{
	int i, j, first = -1, branched = -1;
	for (i = 0; i < n; i++)
	{
		const u32 lo = m[i * 2];
		const int macread = !(lo & 0x80000000u) && (lo >> 25) >= 0x18 && (lo >> 25) <= 0x1B;
		if (fmac[i] && m[i * 2 + 1] != UNOP && first < 0)
			first = i;
		if (m[i * 2 + 1] & VUDIFF_IBIT)
			continue; /* the lower word is I's value, not an op */
		if (first >= 0 && i - first < 4 && macread)
			return 0;
		/* Past a branch's delay slot a new microVU block starts, taken or
		 * not, and it starts with no MAC instance known: the same read of
		 * instance 0 as at the program's start, now after any FMAC */
		if (branched >= 0 && i > branched + 1 && macread)
			return 0;
		if (branched < 0 && vudiff_is_branch(m, i))
			branched = i;
		/* An ILW (0x04) or ILWR whose VI a lower op names within the
		 * load's four cycles: whether that op stalls is the open question
		 * in the note at the end, and the engines answer it differently.
		 * Is or It named at all counts, read or not, to stay clear. */
		if (((!(lo & 0x80000000u) && (lo >> 25) == 0x04) || ((lo & 0x800007FFu) == 0x800003FEu)) && ((lo >> 16) & 0xf))
		{
			const u32 vi = (lo >> 16) & 0xf;
			for (j = i + 1; j < n && j - i < 4; j++)
				if (!(m[j * 2 + 1] & VUDIFF_IBIT) && (((m[j * 2] >> 11) & 0xf) == vi || ((m[j * 2] >> 16) & 0xf) == vi))
					return 0;
		}
	}
	return 1;
}

/* Sequences: random programs of up to six pairs from the same ops, so
 * what passes between ops is checked too -- flag instances and their
 * four-cycle read, Q's pipeline, register allocation carried from one
 * op to the next, an upper and a lower op in one pair. Exact ops alone
 * under the defaults (fp 0), every op under the accuracy options (fp 1),
 * where all of them are exact; both held. ILW/ILWR stay out of the
 * float ones (the note at the end). The flags are read once
 * every op's are out, then Q is waited for before the E-bit. */
int vudiff_seq(int unit, int trials, int verbose, int fp);
int vudiff_seq(int unit, int trials, int verbose, int fp)
{
	const int nops = (int)(sizeof(vudiff_ops) / sizeof(vudiff_ops[0]));
	int upper[64], lower[64];
	int nup = 0, nlo = 0, o, t, bad = 0;

	vudiff_unit = unit;
	vudiff_rec = unit ? &vucpu_rec_vu1 : &vucpu_rec_vu0;
	vudiff_interp = unit ? &vucpu_interp_vu1 : &vucpu_interp_vu0;
	vudiff_msize = unit ? 0x4000 : 0x1000;
	vuRegs[unit].Mem = vudiff_mem;
	vuRegs[unit].Micro = vudiff_micro;
	vudiff_rec->Reset();
	vudiff_normal = 0;
	vudiff_fused = 0;
	vudiff_ulps = 0;
	for (o = 0; o < nops; o++)
	{
		const struct vudiff_op* op = &vudiff_ops[o];
		/* ILW/ILWR in the float sequences: the engines disagree on
		 * whether an integer op reading the loaded VI stalls (the note
		 * at the end), which shifts when Q and the flags land */
		if ((op->fp && !fp) || (fp && !strncmp(op->name, "ILW", 3)))
			continue;
		/* the EFU is VU1's, and only its exact ops take part: the curve
		 * fits differ between the engines by design (vudiff_efu_console) */
		if (op->form == VUDIFF_LOWER_EFU && (!unit || !(op->efuhold & 1)))
			continue;
		if (op->form == VUDIFF_UPPER || op->form == VUDIFF_UPPER_BC)
			upper[nup++] = o;
		else
			lower[nlo++] = o;
	}

	for (t = 0; t < trials; t++)
	{
		u32* m = (u32*)vudiff_micro;
		const int n = 2 + (int)(vudiff_rnd() % 5);
		char what[160] = "";
		int i, firstFmac = -1;
		int fmac[8] = {0, 0, 0, 0, 0, 0, 0, 0};

		vudiff_seed(unit);
		memset(vudiff_micro, 0, sizeof(vudiff_micro));
		for (i = 0; i < 32; i++)
		{
			m[i * 2] = LNOP;
			m[i * 2 + 1] = UNOP;
		}
		for (i = 0; i < n; i++)
		{
			if (vudiff_rnd() % 4)
			{
				const struct vudiff_op* up = &vudiff_ops[upper[vudiff_rnd() % nup]];
				m[i * 2 + 1] = vudiff_encode(up);
				fmac[i] = up->fp;
				if (up->fp && firstFmac < 0)
					firstFmac = i;
			}
			if (vudiff_rnd() % 4)
			{
				const struct vudiff_op* lo = &vudiff_ops[lower[vudiff_rnd() % nlo]];
				/* A MAC read before the block's first MAC write is out
				 * reads that write in microVU (the note at the end) */
				if (firstFmac >= 0 && i - firstFmac < 4 && (lo->code >> 25) >= 0x18 && (lo->code >> 25) <= 0x1B)
					continue;
				m[i * 2] = vudiff_encode(lo);
			}
		}
		/* The I bit on some upper ops: that pair's lower word is then the
		 * value loaded into I, which ADDi/MULi/MADDi (the float
		 * sequences) read, the I-bit pair's own upper op included */
		for (i = 0; i < n; i++)
			if (m[i * 2 + 1] != UNOP && !(vudiff_rnd() % 6))
			{
				m[i * 2 + 1] |= VUDIFF_IBIT;
				m[i * 2] = vudiff_float();
				/* the defaults clamp an exponent-255 I (the note at
				 * the end) */
				if (!fp && (m[i * 2] & 0x7f800000u) == 0x7f800000u)
					m[i * 2] &= ~0x00800000u;
			}
		/* Forward branches, so every program ends: B, BAL and the
		 * conditional ones on random VIs, landing anywhere from the pair
		 * after the delay slot to pair n + 1. That leaves the final FMAND
		 * four cycles past an FMAC in the last delay slot (a branch
		 * starts a block, which microVU starts with no MAC instance
		 * known). None sits in another's delay slot, and none on an
		 * I-bit pair. */
		for (i = 0; i < n; i++)
		{
			u32 op;
			if ((m[i * 2 + 1] & VUDIFF_IBIT) || (i && vudiff_is_branch(m, i - 1)) || vudiff_rnd() % 6)
				continue;
			op = vudiff_branch_ops[vudiff_rnd() % 8];
			m[i * 2] = (op << 25) | ((vudiff_rnd() & 15) << 16) | ((vudiff_rnd() & 15) << 11)
			         | (1 + vudiff_rnd() % (u32)(n - i));
		}
		/* an integer op naming a VI an ILW or ILWR is still loading:
		 * drawn again (the note at the end) */
		if (!vudiff_seq_valid(m, fmac, n))
		{
			t--;
			continue;
		}
		/* the flags read once every op's are out, then Q waited for */
		m[n * 2 + 8] = 0x34000000u | (13u << 16) | (14u << 11);         /* FMAND vi13, vi14 */
		m[n * 2 + 10] = 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21); /* FSAND vi12, 0xfff */
		m[n * 2 + 12] = 0x800003BFu;                                     /* WAITQ */
		m[n * 2 + 13] |= EBIT;

		vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
		memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
		vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
		memcpy(&vudiff_after[1], &vuRegs[unit], sizeof(vuRegs[unit]));
		if (vudiff_compare(unit, 1, what))
		{
			if (bad < verbose)
			{
				/* reduce: drop each op that the difference survives */
				int k;
				for (k = 0; k < n * 2; k++)
				{
					const u32 keep = m[k];
					const u32 keeplo = (k & 1) ? m[k - 1] : 0;
					const u32 nop = (k & 1) ? UNOP : LNOP;
					char w2[160];
					if (keep == nop)
						continue;
					m[k] = nop;
					/* an I-bit upper goes with its immediate: alone, the
					 * value would run as a lower op */
					if ((k & 1) && (keep & VUDIFF_IBIT))
						m[k - 1] = LNOP;
					if (!vudiff_seq_valid(m, fmac, n))
					{
						m[k] = keep;
						if (k & 1)
							m[k - 1] = keeplo;
						continue;
					}
					vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
					memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
					vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
					memcpy(&vudiff_after[1], &vuRegs[unit], sizeof(vuRegs[unit]));
					if (vudiff_compare(unit, 1, w2))
						strcpy(what, w2);
					else
					{
						m[k] = keep;
						if (k & 1)
							m[k - 1] = keeplo;
					}
				}
				printf("  seq:");
				for (i = 0; i < n; i++)
					printf(" %08x/%08x", m[i * 2 + 1], m[i * 2]);
				printf(": %s\n", what);
				if (getenv("MVUEXEC_SEQDBG"))
				{
					vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
					memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
					vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
					memcpy(&vudiff_after[1], &vuRegs[unit], sizeof(vuRegs[unit]));
					printf("     VI0:");
					for (i = 0; i < 16; i++) printf(" %04x", vudiff_start.VI[i].UL & 0xffff);
					printf(" R %08x\n     VIa:", vudiff_start.VI[REG_R].UL);
					for (i = 0; i < 16; i++) printf(" %04x", vudiff_after[0].VI[i].UL & 0xffff);
					printf("\n     VIb:");
					for (i = 0; i < 16; i++) printf(" %04x", vudiff_after[1].VI[i].UL & 0xffff);
					printf("\n     MAC0 %04x ST0 %03x CLIP0 %06x I %08x Q %08x\n", vudiff_start.VI[REG_MAC_FLAG].UL, vudiff_start.VI[REG_STATUS_FLAG].UL, vudiff_start.VI[REG_CLIP_FLAG].UL, vudiff_start.VI[REG_I].UL, vudiff_start.VI[REG_Q].UL);
					printf("     ACC0 %08x %08x %08x %08x\n", vudiff_start.ACC.UL[0], vudiff_start.ACC.UL[1], vudiff_start.ACC.UL[2], vudiff_start.ACC.UL[3]);
					for (i = 0; i < n; i++)
						if (m[i * 2] != LNOP && (m[i * 2] & 0x80000000u))
						{
							const u32 c = m[i * 2];
							const int a = (c >> 11) & 31, b = (c >> 16) & 31;
							printf("     pair %d lower fs VF%d %08x %08x %08x %08x ft VF%d %08x %08x %08x %08x\n", i,
								a, vudiff_start.VF[a].UL[0], vudiff_start.VF[a].UL[1], vudiff_start.VF[a].UL[2], vudiff_start.VF[a].UL[3],
								b, vudiff_start.VF[b].UL[0], vudiff_start.VF[b].UL[1], vudiff_start.VF[b].UL[2], vudiff_start.VF[b].UL[3]);
						}
					printf("     Q %08x vs %08x\n", vudiff_after[0].VI[REG_Q].UL, vudiff_after[1].VI[REG_Q].UL);
					for (i = 0; i < n; i++)
						if (m[i * 2 + 1] != UNOP)
						{
							const u32 c = m[i * 2 + 1];
							const int a = (c >> 11) & 31, b = (c >> 16) & 31, d = (c >> 6) & 31;
							printf("     pair %d fs VF%d %08x %08x %08x %08x ft VF%d %08x %08x %08x %08x | fd VF%d a %08x %08x %08x %08x b %08x %08x %08x %08x\n", i,
								a, vudiff_start.VF[a].UL[0], vudiff_start.VF[a].UL[1], vudiff_start.VF[a].UL[2], vudiff_start.VF[a].UL[3],
								b, vudiff_start.VF[b].UL[0], vudiff_start.VF[b].UL[1], vudiff_start.VF[b].UL[2], vudiff_start.VF[b].UL[3], d,
								vudiff_after[0].VF[d].UL[0], vudiff_after[0].VF[d].UL[1], vudiff_after[0].VF[d].UL[2], vudiff_after[0].VF[d].UL[3],
								vudiff_after[1].VF[d].UL[0], vudiff_after[1].VF[d].UL[1], vudiff_after[1].VF[d].UL[2], vudiff_after[1].VF[d].UL[3]);
						}
				}
			}
			bad++;
		}
	}
	printf("%s: sequences %d of %d differ\n", bad ? "DIFF" : "ok  ", bad, trials);
	return bad;
}

/* Fixed programs over random state: pipeline cases the random
 * sequences found, held under the accuracy options (every op exact).
 * Pairs are lower/upper; the flags are read where the program says. */
/* Lower branch-format encodings (code >> 25: IADDIU 0x08, B 0x20, BAL
 * 0x21, JR 0x24, JALR 0x25, IBEQ 0x28, IBNE 0x29); imm in pairs from the
 * one after the branch */
#define VUDIFF_IADDIU(it, is, imm) (0x10000000u | ((u32)(it) << 16) | ((u32)(is) << 11) | (u32)(imm))
#define VUDIFF_B(imm)              (0x40000000u | (u32)(imm))
#define VUDIFF_BAL(it, imm)        (0x42000000u | ((u32)(it) << 16) | (u32)(imm))
#define VUDIFF_JR(is)              (0x48000000u | ((u32)(is) << 11))
#define VUDIFF_JALR(it, is)        (0x4A000000u | ((u32)(it) << 16) | ((u32)(is) << 11))
#define VUDIFF_IBEQ(it, is, imm)   (0x50000000u | ((u32)(it) << 16) | ((u32)(is) << 11) | (u32)(imm))
#define VUDIFF_IBNE(it, is, imm)   (0x52000000u | ((u32)(it) << 16) | ((u32)(is) << 11) | (u32)(imm))

/* A program's expected VI: unset (0) is not checked */
#define VUDIFF_VI(v)   ((int)(v) + 1)
#define VUDIFF_VI_SEED (-1) /* left as seeded: its pair did not run */

struct vudiff_prog
{
	const char* name;
	u32 code[16][2]; /* lower, upper; 0/0 ends it */
	int vi[16];      /* expected VIs after it, on both engines */
};
static const struct vudiff_prog vudiff_progs[] = {
	/* A divide lands (the earlier SQRT, after the busy-FDIV stall) on
	 * a pair whose upper op writes the VF the lower RSQRT reads: the
	 * pair is swapped, the new RSQRT runs first. The status read just
	 * after must see the SQRT's D/I, not the RSQRT's. */
	{ "SQRT, swapped RSQRT", {
		{ 0x800003BDu | (1u << 16), UNOP },                           /* SQRT Q, vf1x */
		{ 0x800003BEu | (2u << 16) | (3u << 11) | (3u << 23), 0x01e0013Cu | (2u << 16) | (4u << 11) }, /* RSQRT Q, vf3x, vf2w / ITOF0 vf2, vf4 */
		{ 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21), UNOP },    /* FSAND vi12, 0xfff */
		{ 0x800003BFu, UNOP },                                        /* WAITQ */
		{ 0, 0 } } },
	/* The same landing on a pair whose upper op sets FMAC flags: that
	 * instance is seen four cycles on, the D/I at once. */
	{ "SQRT, RSQRT beside MSUBAy", {
		{ 0x800003BDu | (1u << 16), UNOP },
		{ LNOP, UNOP },
		{ 0x800003BEu | (2u << 16) | (3u << 11), 0x01e000FDu | (6u << 16) | (5u << 11) }, /* RSQRT / MSUBAy acc, vf5, vf6y */
		{ 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21), UNOP },
		{ 0x800003BFu, UNOP },
		{ 0, 0 } } },
	/* An FMAC stall lands Q two cycles after a pair that sets FMAC
	 * flags: D/I are out then, that pair's flags two cycles later. */
	{ "SQRT, stalled ADD", {
		{ 0x800003BDu | (1u << 16), UNOP },
		{ LNOP, 0x01e0002Au | (12u << 16) | (11u << 11) | (10u << 6) },  /* MUL vf10, vf11, vf12 */
		{ LNOP, 0x01e00028u | (13u << 16) | (10u << 11) | (9u << 6) },   /* ADD vf9, vf10, vf13 */
		{ LNOP, UNOP },
		{ 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21), UNOP },
		{ 0x800003BFu, UNOP },
		{ 0, 0 } } },
	/* CLIP reads fs.xyz whatever its dest field holds: a CLIP.w still
	 * waits on the SUB that writes vf12.yz, and so does the RSQRT's Q
	 * landing, timed against it, for the status read */
	{ "RSQRT, CLIP.w after SUBy", {
		{ 0x800003BEu | (28u << 16) | (8u << 11) | (1u << 21) | (2u << 23), UNOP }, /* RSQRT Q, vf8y, vf28z */
		{ LNOP, UNOP },
		{ LNOP, UNOP },
		{ LNOP, 0x00c00005u | (20u << 16) | (19u << 11) | (12u << 6) },  /* SUBy vf12yz, vf19, vf20y */
		{ LNOP, UNOP },
		{ LNOP, 0x002001FFu | (11u << 16) | (12u << 11) },               /* CLIP.w vf12, vf11 */
		{ LNOP, UNOP }, { LNOP, UNOP }, { LNOP, UNOP }, { LNOP, UNOP }, { LNOP, UNOP },
		{ 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21), UNOP },
		{ 0x800003BFu, UNOP },
		{ 0, 0 } } },
	/* Jumps through a VI and branches in a delay slot: what runs, what
	 * links. Every target is a known pair of the program, ahead of the
	 * E-bit pair (the random sequences leave all of these out). The
	 * IADDIUs mark which pairs ran: vi3..vi7 are left as seeded where a
	 * pair is skipped. */
	{ "JALR forward through a VI", {
		{ VUDIFF_IADDIU(1, 0, 6), UNOP },  /* vi1 = pair 6 */
		{ LNOP, UNOP },
		{ VUDIFF_JALR(2, 1), UNOP },       /* vi2 = pair 4, the one after the delay slot */
		{ VUDIFF_IADDIU(3, 0, 0x33), UNOP }, /* delay slot: runs */
		{ VUDIFF_IADDIU(4, 0, 0x44), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(5, 0, 0x55), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(6, 0, 0x66), UNOP }, /* the target */
		{ 0, 0 } }, { 0, VUDIFF_VI(6), VUDIFF_VI(4), VUDIFF_VI(0x33), VUDIFF_VI_SEED, VUDIFF_VI_SEED, VUDIFF_VI(0x66) } },
	/* B in B's delay slot: the first target's one pair runs, then the
	 * second branch is taken */
	{ "B in a B's delay slot", {
		{ VUDIFF_B(3), UNOP },               /* to pair 4 */
		{ VUDIFF_B(4), UNOP },               /* delay slot: to pair 6 */
		{ VUDIFF_IADDIU(3, 0, 0x33), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(4, 0, 0x44), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(5, 0, 0x55), UNOP }, /* the first target: runs */
		{ VUDIFF_IADDIU(6, 0, 0x66), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(7, 0, 0x77), UNOP }, /* the second target */
		{ 0, 0 } }, { 0, 0, 0, VUDIFF_VI_SEED, VUDIFF_VI_SEED, VUDIFF_VI(0x55), VUDIFF_VI_SEED, VUDIFF_VI(0x77) } },
	/* JALR in BAL's delay slot (Evil Dead: Fistfull of Boomstick): BAL
	 * links the pair after its delay slot, JALR the pair after the
	 * first target's */
	{ "JALR in a BAL's delay slot", {
		{ VUDIFF_IADDIU(1, 0, 8), UNOP },    /* vi1 = pair 8 */
		{ LNOP, UNOP },
		{ VUDIFF_BAL(15, 2), UNOP },         /* to pair 5, vi15 = pair 4 */
		{ VUDIFF_JALR(2, 1), UNOP },         /* delay slot: to pair 8, vi2 = pair 6 */
		{ VUDIFF_IADDIU(3, 0, 0x33), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(4, 0, 0x44), UNOP }, /* the first target: runs */
		{ VUDIFF_IADDIU(5, 0, 0x55), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(6, 0, 0x66), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(7, 0, 0x77), UNOP }, /* the second target */
		{ 0, 0 } }, { 0, VUDIFF_VI(8), VUDIFF_VI(6), VUDIFF_VI_SEED, VUDIFF_VI(0x44), VUDIFF_VI_SEED, VUDIFF_VI_SEED, VUDIFF_VI(0x77), 0, 0, 0, 0, 0, 0, 0, VUDIFF_VI(4) } },
	/* A conditional branch not taken in B's delay slot changes nothing */
	{ "IBNE not taken in a B's delay slot", {
		{ VUDIFF_B(3), UNOP },               /* to pair 4 */
		{ VUDIFF_IBNE(0, 0, 1), UNOP },      /* delay slot: vi0 == vi0, not taken */
		{ VUDIFF_IADDIU(3, 0, 0x33), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(4, 0, 0x44), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(5, 0, 0x55), UNOP }, /* the target: runs */
		{ VUDIFF_IADDIU(6, 0, 0x66), UNOP }, /* and on */
		{ 0, 0 } }, { 0, 0, 0, VUDIFF_VI_SEED, VUDIFF_VI_SEED, VUDIFF_VI(0x55), VUDIFF_VI(0x66) } },
	/* JR in a taken IBEQ's delay slot */
	{ "JR in an IBEQ's delay slot", {
		{ VUDIFF_IADDIU(1, 0, 7), UNOP },    /* vi1 = pair 7 */
		{ LNOP, UNOP },
		{ VUDIFF_IBEQ(0, 0, 2), UNOP },      /* taken, to pair 5 */
		{ VUDIFF_JR(1), UNOP },              /* delay slot: to pair 7 */
		{ VUDIFF_IADDIU(3, 0, 0x33), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(4, 0, 0x44), UNOP }, /* the first target: runs */
		{ VUDIFF_IADDIU(5, 0, 0x55), UNOP }, /* skipped */
		{ VUDIFF_IADDIU(6, 0, 0x66), UNOP }, /* the second target */
		{ 0, 0 } }, { 0, VUDIFF_VI(7), 0, VUDIFF_VI_SEED, VUDIFF_VI(0x44), VUDIFF_VI_SEED, VUDIFF_VI(0x66) } },
};

int vudiff_progs_run(int unit, int trials, int verbose);
int vudiff_progs_run(int unit, int trials, int verbose)
{
	int p, t, total = 0;
	vudiff_unit = unit;
	vudiff_rec = unit ? &vucpu_rec_vu1 : &vucpu_rec_vu0;
	vudiff_interp = unit ? &vucpu_interp_vu1 : &vucpu_interp_vu0;
	vudiff_msize = unit ? 0x4000 : 0x1000;
	vuRegs[unit].Mem = vudiff_mem;
	vuRegs[unit].Micro = vudiff_micro;
	vudiff_rec->Reset();
	vudiff_normal = 0;
	vudiff_fused = 0;
	vudiff_ulps = 0;
	for (p = 0; p < (int)(sizeof(vudiff_progs) / sizeof(vudiff_progs[0])); p++)
	{
		int bad = 0;
		for (t = 0; t < trials; t++)
		{
			u32* m = (u32*)vudiff_micro;
			char what[160] = "";
			int i;
			vudiff_seed(unit);
			memset(vudiff_micro, 0, sizeof(vudiff_micro));
			for (i = 0; i < 32; i++)
			{
				m[i * 2] = LNOP;
				m[i * 2 + 1] = UNOP;
			}
			for (i = 0; i < 16 && (vudiff_progs[p].code[i][0] || vudiff_progs[p].code[i][1]); i++)
			{
				m[i * 2] = vudiff_progs[p].code[i][0];
				m[i * 2 + 1] = vudiff_progs[p].code[i][1];
			}
			m[i * 2 + 1] |= EBIT;
			vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
			memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
			vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
			memcpy(&vudiff_after[1], &vuRegs[unit], sizeof(vuRegs[unit]));
			for (i = 0; i < 16 && !what[0]; i++)
			{
				const int e = vudiff_progs[p].vi[i];
				const u32 want = e == VUDIFF_VI_SEED ? (vudiff_start.VI[i].UL & 0xffff) : (u32)(e - 1);
				if (e && (vudiff_after[0].VI[i].UL & 0xffff) != want)
					sprintf(what, "VI%d %04x, expected %04x", i, vudiff_after[0].VI[i].UL & 0xffff, want);
			}
			if (what[0] || vudiff_compare(unit, 1, what))
			{
				if (bad < verbose)
					printf("  %s: %s\n", vudiff_progs[p].name, what);
				bad++;
			}
		}
		printf("%s: %s %d of %d differ\n", bad ? "DIFF" : "ok  ", vudiff_progs[p].name, bad, trials);
		total += bad;
	}
	return total;
}

/* Fill the vector register cache with dirty ITOF0 results. The
 * divider's scratch registers evict some of them. A zero divisor
 * must not skip the stores for those evictions. */
static int vudiff_div_spills(int unit)
{
	const u32 saved_rng = vudiff_rng;
	int op, i, bad = 0;
	u32* m = (u32*)vudiff_micro;
	for (op = 0; op < 2; op++)
	{
		vudiff_seed(unit);
		memset(vudiff_micro, 0, sizeof(vudiff_micro));
		for (i = 0; i < 24; i++)
		{
			m[2 * i] = LNOP;
			m[2 * i + 1] = 0x01e0013cu | ((i + 1u) << 16); /* ITOF0 vfN, vf0 */
		}
		m[48] = (op ? 0x800003beu : 0x800003bcu) | (3u << 21); /* vf0.w / vf0.x */
		m[49] = UNOP;
		m[50] = 0x800003bfu; /* WAITQ */
		m[51] = UNOP | EBIT;
		m[52] = LNOP;
		m[53] = UNOP;
		vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
		memcpy(&vudiff_after[0], &vuRegs[unit], sizeof(vuRegs[unit]));
		vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
		for (i = 1; i <= 24; i++)
			if (memcmp(&vudiff_after[0].VF[i], &vuRegs[unit].VF[i], sizeof(vuRegs[unit].VF[i])))
			{
				printf("VU%d %s by zero lost VF%d\n", unit, op ? "RSQRT" : "DIV", i);
				bad++;
			}
	}
	vudiff_rng = saved_rng;
	return bad;
}

/* Under the flag hack (the default) a block entered without an exact
 * match is found by part of its entry state. Two paths reach one block
 * here, a divide by zero on one only, so the last STATUS is in a
 * different instance on each; four FMAC ops later a status read must
 * still see the divide's D and DS. The path without the divide is built
 * first: a lookup that left the STATUS instance out handed its block to
 * the other path, which then read the status from before the divide. */
static int vudiff_hack_status_instance(int unit)
{
	static const u32 prog[][2] = {
		{ VUDIFF_IBEQ(1, 0, 6), UNOP },                             /* 0: vi1 == 0: on to pair 7 */
		{ LNOP, UNOP },
		{ LNOP, UNOP },                                             /* 2: no divide */
		{ VUDIFF_B(9), UNOP },                                      /* 3: to pair 13 */
		{ LNOP, UNOP }, { LNOP, UNOP }, { LNOP, UNOP },
		{ 0x800003BCu | (3u << 21), UNOP },                         /* 7: DIV Q, vf0w / vf0x */
		{ 0x800003BFu, UNOP },                                      /* 8: WAITQ */
		{ LNOP, UNOP },
		{ VUDIFF_B(2), UNOP },                                      /* 10: to pair 13 */
		{ LNOP, UNOP }, { LNOP, UNOP },
		{ LNOP, 0x01e00028u | (1u << 6) },                          /* 13..16: ADD vf1, vf0, vf0 */
		{ LNOP, 0x01e00028u | (1u << 6) },
		{ LNOP, 0x01e00028u | (1u << 6) },
		{ LNOP, 0x01e00028u | (1u << 6) },
		{ LNOP, UNOP }, { LNOP, UNOP },
		{ 0x2C000000u | (12u << 16) | 0x7ffu | (1u << 21), UNOP },  /* 19: FSAND vi12, 0xfff */
		{ LNOP, UNOP | EBIT },
		{ LNOP, UNOP },
	};
	const u32 saved_rng = vudiff_rng;
	u32* m = (u32*)vudiff_micro;
	int path, bad = 0;
	EmuConfig.Speedhacks.vuFlagHack = 1;
	for (path = 0; path < 2; path++)
	{
		u32 want;
		vudiff_seed(unit);
		vudiff_start.VI[1].UL = (u32)path; /* 0: the path with the divide */
		memset(vudiff_micro, 0, sizeof(vudiff_micro));
		memcpy(m, prog, sizeof(prog));
		vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
		want = vuRegs[unit].VI[12].UL & 0xffff;
		vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
		if ((vuRegs[unit].VI[12].UL & 0xffff) != want || (!path && (want & 0x820) != 0x820))
		{
			printf("VU%d flag hack, %s the divide: status read %03x, the interpreter %03x\n", unit,
				path ? "without" : "after", vuRegs[unit].VI[12].UL & 0xffff, want);
			bad++;
		}
	}
	EmuConfig.Speedhacks.vuFlagHack = 0;
	vudiff_rng = saved_rng;
	printf("%s: flag hack, a block reached with the status in two instances\n", bad ? "DIFF" : "ok  ");
	return bad;
}

/* The three sweeps -- exact ops, float ops under the accuracy options,
 * float ops under the defaults on the normal range -- on VU1 and VU0.
 * Returns how many sweeps had a difference. */
int vudiff_all(int trials, int verbose);
int vudiff_all(int trials, int verbose)
{
	int unit, failures = 0;
	for (unit = 1; unit >= 0; unit--)
	{
		printf("== VU%d: exact ops ==\n", unit);
		if (vudiff_run(unit, trials, verbose, 0))
			failures++;
		if (vudiff_seq(unit, trials * 20, verbose, 0))
			failures++;
		EmuConfig.Cpu.Recompiler.EnableVuExactMul = 1;
		EmuConfig.Cpu.Recompiler.EnableVuExactDiv = 1;
		EmuConfig.Cpu.Recompiler.EnableVuAccurateAddSub = 1;
		printf("== VU%d: float ops, exact mul/div, accurate add/sub ==\n", unit);
		if (vudiff_run(unit, trials, verbose, 1))
			failures++;
		if (vudiff_progs_run(unit, trials, verbose))
			failures++;
		if (vudiff_seq(unit, trials * 20, verbose, 1))
			failures++;
		EmuConfig.Cpu.Recompiler.EnableVuExactMul = 0;
		EmuConfig.Cpu.Recompiler.EnableVuExactDiv = 0;
		EmuConfig.Cpu.Recompiler.EnableVuAccurateAddSub = 0;
		printf("== VU%d: float ops, defaults, normal range ==\n", unit);
		if (vudiff_div_spills(unit))
			failures++;
		if (vudiff_hack_status_instance(unit))
			failures++;
		if (vudiff_run(unit, trials, verbose, 2))
			failures++;
	}
	return failures;
}

/* Left out, open until a console test settles them:
 *
 * - ILW/ILWR with more than one dest field, which load one word: the
 *   engines take different fields, and the VU's choice is not known.
 *
 * - MAC with an O bit set going into MADDA/MSUBA under the defaults:
 *   the interpreter holds ACC on that lane (ps2f_madd's acc_of, the
 *   hardware model); x86 microVU models it under the accuracy options
 *   only.
 * - The defaults off the normal range: the host-float recompiler
 *   flushes denormals as the host does, reads exponent-255 values as
 *   IEEE infinities and NaNs (clamped to FLT_MAX where the clamp
 *   options say), and sets no O or U flag; the accuracy options are
 *   what model those. On the normal range (fp 2) it is held to the
 *   interpreter up to the host's rounding.
 * - Flags at an E-bit nothing in the program read, on VU1: the
 *   recompiler leaves MAC/STATUS as they were, the interpreter updates
 *   them. VU0 forces them exact at its E-bit (COP2 reads them). On VU1
 *   only a following VU1 program that reads a flag before it sets one,
 *   or VU0 reading VU1's flag registers through 0x4000, could see it;
 *   no game is known to, and forcing them would cost every VU1 program.
 * - A MAC read (FMEQ/FMAND/FMOR) before the program's first MAC write
 *   is out: microVU starts a block with no MAC instance known (unlike
 *   STATUS and CLIP, it does not carry which one is current: the flag
 *   hack lets blocks differing only there share code), so the read
 *   takes instance 0, which that first write may already have filled.
 *   The sequences keep clear of it (vudiff_seq_valid).
 * - An integer op (IADD, ISWR, LQD's VI...) reading the VI an ILW or
 *   ILWR loaded within four cycles: microVU stalls it until the load's
 *   four-cycle latency is out (analyzeVIreg2), the interpreter reads it
 *   at once and stalls only branches (_vuTestALUStalls). The value read
 *   is the same; the time is not, and with it when Q and the flags
 *   land. Which the VU does a console test should settle; the float
 *   sequences leave ILW/ILWR out, and the exact ones any op naming the
 *   loaded VI within those four cycles (vudiff_seq_valid).
 * - An I-bit immediate with exponent 255, on the defaults: microVU
 *   clamps it to the largest finite value as it loads I, for its host
 *   float; the interpreter, and microVU under exact multiply with
 *   accurate add/sub, keep it as loaded, as the EE reads it back (CFC2
 *   vi21). The integer sequences, which run on the defaults, draw I
 *   without exponent 255.
 * - A MAC read past a branch's delay slot: a new microVU block starts
 *   there with no MAC instance known, as at the program's start (the
 *   note above). The sequences keep MAC reads before any branch, and
 *   branch no further than pair n + 1, which keeps the final FMAND four
 *   cycles past the last delay slot.
 * - RSQRT's flags for a negative root and for 0/0 (I; I alone) follow
 *   the default recompiler and DIV; the model has no I for a negative
 *   root. A console test should settle both.
 */

/* EFU against the console captures (ps2autotests tests/vu/lower/efu.expected):
 * each op on VF1 = one constant vector (scalar ops read fsf = z), then
 * WAITP and MFP, as efu.cpp runs it. Scores the interpreter and the
 * recompiler, reported (EFUV=1 lists the misses); returns how many ops
 * the recompiler scores below the interpreter on. */
/* One EFU op on fs = v through both engines, P read back with WAITP and
 * MFP: out[0] interpreter, out[1] recompiler on the defaults, out[2] the
 * recompiler under exact divide */
static void vudiff_efu_case(u32 code, int scalar, const u32* v, u32* out)
{
	u32* m = (u32*)vudiff_micro;
	int i;
	memset(&vudiff_start, 0, sizeof(vudiff_start));
	vudiff_start.VF[0].UL[3] = 0x3f800000u;
	vudiff_start.VI[REG_R].UL = 0x3f800000u;
	for (i = 0; i < 4; i++) vudiff_start.VF[1].UL[i] = v[i];
	memset(vudiff_micro, 0, sizeof(vudiff_micro));
	for (i = 0; i < 16; i++) { m[i * 2] = LNOP; m[i * 2 + 1] = UNOP; }
	m[0] = code | (1u << 11) | (scalar ? (2u << 21) : 0);
	m[2] = 0x800007BFu;
	m[4] = 0x8000067Cu | (0xFu << 21) | (2u << 16);
	m[7] |= EBIT;
	vudiff_exec(vudiff_interp, vudiff_memA, vudiff_peer[0]);
	out[0] = vuRegs[1].VF[2].UL[0];
	vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
	out[1] = vuRegs[1].VF[2].UL[0];
	EmuConfig.Cpu.Recompiler.EnableVuExactDiv = 1;
	vudiff_exec(vudiff_rec, vudiff_memB, vudiff_peer[1]);
	EmuConfig.Cpu.Recompiler.EnableVuExactDiv = 0;
	out[2] = vuRegs[1].VF[2].UL[0];
}

static void vudiff_efu_setup(void)
{
	vudiff_unit = 1; vudiff_rec = &vucpu_rec_vu1; vudiff_interp = &vucpu_interp_vu1; vudiff_msize = 0x4000;
	vuRegs[1].Mem = vudiff_mem; vuRegs[1].Micro = vudiff_micro; vudiff_rec->Reset();
}

/* Held: console results (ps2autotests tests/vu/lower/efu.expected) that
 * the interpreter and the recompilers under exact divide must give --
 * exponent 255 as a finite value, a zero vector's reciprocals, the
 * arctangents' zero divisor and their chopped pi/4. Every case here
 * failed before the EFU ran in PS2 arithmetic. */
int vudiff_efu_held(void);
int vudiff_efu_held(void)
{
	static const struct { const char* n; u32 code; int scalar; u32 v[4]; u32 console; } cs[] = {
		{ "ESADD of -max",          0x8000073Cu | (0xEu << 21), 0, {0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu}, 0x7FFFFFFFu },
		{ "ESADD of exponent 255",  0x8000073Cu | (0xEu << 21), 0, {0x7F800001u,0x7F800001u,0x7F800001u,0x7F800001u}, 0x7FFFFFFFu },
		{ "ERSADD of zero",         0x8000073Du | (0xEu << 21), 0, {0,0,0,0}, 0x7FFFFFFFu },
		{ "ERSADD of max",          0x8000073Du | (0xEu << 21), 0, {0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu}, 0 },
		{ "ERSADD of one",          0x8000073Du | (0xEu << 21), 0, {0x3F800000u,0x3F800000u,0x3F800000u,0x3F800000u}, 0x3EAAAAABu },
		{ "ELENG of max",           0x8000073Eu | (0xEu << 21), 0, {0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu}, 0x5FB504F3u },
		{ "ELENG of pi",            0x8000073Eu | (0xEu << 21), 0, {0x40490FDBu,0x40490FDBu,0x40490FDBu,0x40490FDBu}, 0x40AE1FEFu },
		{ "ERLENG of -0",           0x8000073Fu | (0xEu << 21), 0, {0x80000000u,0x80000000u,0x80000000u,0x80000000u}, 0x7FFFFFFFu },
		{ "ERLENG of exponent 255", 0x8000073Fu | (0xEu << 21), 0, {0x7F800001u,0x7F800001u,0x7F800001u,0x7F800001u}, 0x1F3504F3u },
		{ "ESUM of exponent 255",   0x8000077Eu | (0xFu << 21), 0, {0x7F800001u,0x7F800001u,0x7F800001u,0x7F800001u}, 0x7FFFFFFFu },
		{ "EATAN of max",           0x800007FDu, 1, {0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu}, 0x3FC90FD9u },
		{ "EATAN of -max",          0x800007FDu, 1, {0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu}, 0x3FC90FD9u },
		{ "EATAN of -1",            0x800007FDu, 1, {0xBF800000u,0xBF800000u,0xBF800000u,0xBF800000u}, 0xFFC90FD7u },
		{ "EATAN of 1",             0x800007FDu, 1, {0x3F800000u,0x3F800000u,0x3F800000u,0x3F800000u}, 0x3F490FDAu },
		{ "EATAN of pi",            0x800007FDu, 1, {0x40490FDBu,0x40490FDBu,0x40490FDBu,0x40490FDBu}, 0x3FA19DC4u },
		{ "EATANxy of zero",        0x8000077Cu | (0xCu << 21), 0, {0,0,0,0}, 0x7FC90FD7u },
		{ "EATANxy of -0",          0x8000077Cu | (0xCu << 21), 0, {0x80000000u,0x80000000u,0x80000000u,0x80000000u}, 0xFFC90FD7u },
		{ "EATANxy of 4,3",         0x8000077Cu | (0xCu << 21), 0, {0x40800000u,0x40400000u,0x40000000u,0x3F800000u}, 0x3F24BC7Du },
		{ "EATANxz of 4,2",         0x8000077Du | (0xAu << 21), 0, {0x40800000u,0x40400000u,0x40000000u,0x3F800000u}, 0x3EED6339u },
		{ "EATANxz of max",         0x8000077Du | (0xAu << 21), 0, {0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu}, 0x3F490FDAu },
	};
	int c, bad = 0;
	vudiff_efu_setup();
	for (c = 0; c < (int)(sizeof(cs) / sizeof(cs[0])); c++)
	{
		u32 out[3];
		vudiff_efu_case(cs[c].code, cs[c].scalar, cs[c].v, out);
		if (out[0] != cs[c].console || out[2] != cs[c].console)
		{
			printf("FAIL: %-22s console %08x interp %08x rec exactdiv %08x\n", cs[c].n, cs[c].console, out[0], out[2]);
			bad++;
		}
	}
	printf(bad ? "DIFF: EFU console cases %d of %d\n" : "ok  : EFU console cases, interp and rec exactdiv (%d of %d differ)\n",
		bad, (int)(sizeof(cs) / sizeof(cs[0])));
	return bad != 0;
}

int vudiff_efu_console(const char* path);
int vudiff_efu_console(const char* path)
{
	static const struct { const char* n; u32 code; int scalar; } ops[] = {
		{ "EATAN", 0x800007FDu, 1 }, { "EATANxy", 0x8000077Cu | (0xCu << 21), 0 }, { "EATANxz", 0x8000077Du | (0xAu << 21), 0 },
		{ "EEXP", 0x800007FEu, 1 }, { "ELENG", 0x8000073Eu | (0xEu << 21), 0 }, { "ERCPR", 0x800007BEu, 1 },
		{ "ERLENG", 0x8000073Fu | (0xEu << 21), 0 }, { "ERSADD", 0x8000073Du | (0xEu << 21), 0 }, { "ERSQRT", 0x800007BDu, 1 },
		{ "ESADD", 0x8000073Cu | (0xEu << 21), 0 }, { "ESIN", 0x800007FCu, 1 }, { "ESQRT", 0x800007BCu, 1 },
		{ "ESUM", 0x8000077Eu | (0xFu << 21), 0 },
	};
	static const struct { const char* n; u32 v[4]; } cv[] = {
		{ "CVF_ZERO", {0,0,0,0} }, { "CVF_NEGZERO", {0x80000000u,0x80000000u,0x80000000u,0x80000000u} },
		{ "CVF_MAX", {0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu,0x7FFFFFFFu} }, { "CVF_MIN", {0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu} },
		{ "CVF_MAX_MANTISSA", {0x3FFFFFFFu,0x3FFFFFFFu,0x3FFFFFFFu,0x3FFFFFFFu} }, { "CVF_MAX_EXP", {0x7F800001u,0x7F800001u,0x7F800001u,0x7F800001u} },
		{ "CVF_MIN_EXP", {1,1,1,1} }, { "CVF_ONE", {0x3F800000u,0x3F800000u,0x3F800000u,0x3F800000u} },
		{ "CVF_NEGONE", {0xBF800000u,0xBF800000u,0xBF800000u,0xBF800000u} }, { "CVF_GARBAGE1", {0x1337,0x1337,0x1337,0x1337} },
		{ "CVF_GARBAGE2", {0xDEADBEEFu,0xDEADBEEFu,0xDEADBEEFu,0xDEADBEEFu} }, { "CVF_INCREASING", {0x3F800000u,0x40000000u,0x40400000u,0x40800000u} },
		{ "CVF_DECREASING", {0x40800000u,0x40400000u,0x40000000u,0x3F800000u} }, { "CVF_PI_OVER2", {0x3FC90FDBu,0x3FC90FDBu,0x3FC90FDBu,0x3FC90FDBu} },
		{ "CVF_PI", {0x40490FDBu,0x40490FDBu,0x40490FDBu,0x40490FDBu} }, { "CVF_3PI_OVER2", {0x4096CBE4u,0x4096CBE4u,0x4096CBE4u,0x4096CBE4u} },
	};
	FILE* f = fopen(path, "r");
	char line[256];
	int score[13][3], total[13], o, below = 0;
	memset(score, 0, sizeof(score));
	memset(total, 0, sizeof(total));
	if (!f)
		return 0;
	vudiff_efu_setup();
	while (fgets(line, sizeof(line), f))
	{
		char on[32], cn[32];
		unsigned exp;
		int c, i;
		if (sscanf(line, " %31s %31[^:]: %x", on, cn, &exp) != 3)
			continue;
		for (o = 0; o < 13 && strcmp(ops[o].n, on); o++) { }
		for (c = 0; c < 16 && strcmp(cv[c].n, cn); c++) { }
		if (o == 13 || c == 16)
			continue;
		{
			u32 out[3];
			vudiff_efu_case(ops[o].code, ops[o].scalar, cv[c].v, out);
			total[o]++;
			for (i = 0; i < 3; i++)
				score[o][i] += out[i] == exp;
			if (getenv("EFUV") && (out[0] != exp || out[1] != exp || out[2] != exp))
				printf("    %-8s %-17s console %08x interp %08x rec %08x rec exactdiv %08x\n", on, cn, exp, out[0], out[1], out[2]);
		}
	}
	fclose(f);
	for (o = 0; o < 13; o++)
	{
		printf("  %-8s interp %2d/%d  rec %2d/%d  rec exactdiv %2d/%d console cases\n", ops[o].n,
			score[o][0], total[o], score[o][1], total[o], score[o][2], total[o]);
		if (score[o][1] < score[o][0])
			below++;
	}
	return below;
}
