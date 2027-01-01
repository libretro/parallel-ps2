/* VU0 micro-mode probes for libretro/parallel-ps2 issue #197.
 *
 * Every microprogram is a list of instruction pairs: the lower word
 * first (address +0), then the upper (+4). The words are given encoded,
 * so no VU assembler is needed; the macros below are how each was made.
 * A program ends at the pair after the one carrying the E bit.
 *
 * Shared by the console probe (main.c) and the emulator harness, so
 * both run exactly the same words. Plain C89. */
#ifndef VU0MICRO_PROGS_H
#define VU0MICRO_PROGS_H

/* fields */
#define VP_DEST(d)   ((unsigned)(d) << 21)
#define VP_FT(r)     ((unsigned)(r) << 16)
#define VP_FS(r)     ((unsigned)(r) << 11)
#define VP_FD(r)     ((unsigned)(r) << 6)
#define VP_X 8
#define VP_Y 4
#define VP_Z 2
#define VP_W 1
#define VP_XYZW 15
#define VP_EBIT 0x40000000u

/* upper */
#define VP_UNOP                0x000002FFu
#define VP_SUB(d, fd, fs, ft)  (VP_DEST(d) | VP_FT(ft) | VP_FS(fs) | VP_FD(fd) | 0x2Cu)
#define VP_MAX(d, fd, fs, ft)  (VP_DEST(d) | VP_FT(ft) | VP_FS(fs) | VP_FD(fd) | 0x2Bu)
#define VP_ABS(d, ft, fs)      (VP_DEST(d) | VP_FT(ft) | VP_FS(fs) | 0x1FDu)

/* lower */
#define VP_LNOP                0x8000033Cu
#define VP_IMM11(i)            ((unsigned)(i) & 0x7FFu)
#define VP_ILW(d, it, is, imm) ((0x04u << 25) | VP_DEST(d) | VP_FT(it) | VP_FS(is) | VP_IMM11(imm))
#define VP_ISW(d, it, is, imm) ((0x05u << 25) | VP_DEST(d) | VP_FT(it) | VP_FS(is) | VP_IMM11(imm))
#define VP_LQ(d, ft, is, imm)  ((0x00u << 25) | VP_DEST(d) | VP_FT(ft) | VP_FS(is) | VP_IMM11(imm))
#define VP_SQ(d, fs, it, imm)  ((0x01u << 25) | VP_DEST(d) | VP_FT(it) | VP_FS(fs) | VP_IMM11(imm))
/* IADDIU's 15-bit immediate: bits 10:0 and 24:21 */
#define VP_IADDIU(it, is, imm) ((0x08u << 25) | VP_FT(it) | VP_FS(is) | ((unsigned)(imm) & 0x7FFu) | \
	((((unsigned)(imm) >> 11) & 0xFu) << 21))
/* FSSET/FSAND's 12-bit immediate: bit 11 at bit 21, bits 10:0 below */
#define VP_FSSET(imm)          ((0x15u << 25) | ((((unsigned)(imm) >> 11) & 1u) << 21) | ((unsigned)(imm) & 0x7FFu))
#define VP_FSAND(it, imm)      ((0x16u << 25) | VP_FT(it) | ((((unsigned)(imm) >> 11) & 1u) << 21) | ((unsigned)(imm) & 0x7FFu))
#define VP_IADD(id, is, it)    (0x80000000u | VP_FT(it) | VP_FS(is) | VP_FD(id) | 0x30u)
/* fsf/ftf: the field, 0 x .. 3 w */
#define VP_DIV(fs, fsf, ft, ftf)   (0x80000000u | ((unsigned)(ftf) << 23) | ((unsigned)(fsf) << 21) | VP_FT(ft) | VP_FS(fs) | 0x3BCu)
#define VP_RSQRT(fs, fsf, ft, ftf) (0x80000000u | ((unsigned)(ftf) << 23) | ((unsigned)(fsf) << 21) | VP_FT(ft) | VP_FS(fs) | 0x3BEu)
#define VP_WAITQ               0x800003BFu
#define VP_LQD(d, ft, is)      (0x80000000u | VP_DEST(d) | VP_FT(ft) | VP_FS(is) | 0x37Eu)
#define VP_SQD(d, fs, it)      (0x80000000u | VP_DEST(d) | VP_FT(it) | VP_FS(fs) | 0x37Fu)

#define VP_NOPS                VP_LNOP, VP_UNOP
#define VP_END                 VP_LNOP, VP_UNOP | VP_EBIT, VP_LNOP, VP_UNOP

/* 1: sticky STATUS across ABS and MAX. VF0 - VF0 is zero in every
 * field: Z and its sticky bit set. FSSET 0 clears the sticky bits;
 * then STATUS is read before ABS, after ABS and after MAX (which set no
 * MAC flags), each four pairs on. vf3 is set from the EE. */
static const unsigned vp_sticky[] = {
	VP_LNOP, VP_SUB(VP_XYZW, 1, 0, 0),
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_FSSET(0x000), VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_FSAND(1, 0xFFF), VP_UNOP,
	VP_LNOP, VP_ABS(VP_XYZW, 2, 3),
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_FSAND(2, 0xFFF), VP_UNOP,
	VP_LNOP, VP_MAX(VP_XYZW, 4, 3, 3),
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_FSAND(3, 0xFFF), VP_UNOP,
	VP_NOPS, VP_NOPS,
	VP_END
};

/* 2: ILW with several fields, from VU0 data quadword 0 (x 0x1111,
 * y 0x2222, z 0x3333, w 0x4444), base vi2 = 0, each into its own VI. */
static const unsigned vp_ilw[] = {
	VP_ILW(VP_X | VP_Y, 1, 2, 0), VP_UNOP,
	VP_ILW(VP_Y | VP_Z, 3, 2, 0), VP_UNOP,
	VP_ILW(VP_Z | VP_W, 4, 2, 0), VP_UNOP,
	VP_ILW(VP_X | VP_W, 5, 2, 0), VP_UNOP,
	VP_ILW(VP_XYZW, 6, 2, 0), VP_UNOP,
	VP_ILW(VP_X, 7, 2, 0), VP_UNOP,   /* control: one field */
	VP_ILW(VP_W, 8, 2, 0), VP_UNOP,   /* control: one field */
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_END
};

/* 3a: fill VU1's VF1..VF31, mapped into VU0's data space from quadword
 * 0x401 on, with 0x1001..0x101F in every field (ISW zero-extends), so
 * a value read through that area names the register it came from.
 * vi1 = 0x400 base, vi2 the value. */
#define VP_FILL1(n) VP_IADDIU(2, 0, 0x1000 + (n)), VP_UNOP, VP_NOPS, VP_ISW(VP_XYZW, 2, 1, (n)), VP_UNOP
static const unsigned vp_vu1fill[] = {
	VP_IADDIU(1, 0, 0x400), VP_UNOP,
	VP_NOPS,
	VP_FILL1(1), VP_FILL1(2), VP_FILL1(3), VP_FILL1(4), VP_FILL1(5), VP_FILL1(6), VP_FILL1(7), VP_FILL1(8),
	VP_FILL1(9), VP_FILL1(10), VP_FILL1(11), VP_FILL1(12), VP_FILL1(13), VP_FILL1(14), VP_FILL1(15), VP_FILL1(16),
	VP_FILL1(17), VP_FILL1(18), VP_FILL1(19), VP_FILL1(20), VP_FILL1(21), VP_FILL1(22), VP_FILL1(23), VP_FILL1(24),
	VP_FILL1(25), VP_FILL1(26), VP_FILL1(27), VP_FILL1(28), VP_FILL1(29), VP_FILL1(30), VP_FILL1(31),
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_END
};

/* 3b: LQD.xyzw vf1, (--vi0). */
static const unsigned vp_lqd[] = {
	VP_LQD(VP_XYZW, 1, 0), VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_END
};

/* 3c: SQD.xyzw vf2, (--vi0). */
static const unsigned vp_sqd[] = {
	VP_SQD(VP_XYZW, 2, 0), VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_END
};

/* 3d: copy VU1's VF0..VF31 (VU0 quadwords 0x400..0x41F) to VU0 data
 * quadwords 0xC0..0xDF, for the EE to read back. vi1 = 0x400, vi3 = 0xC0. */
#define VP_COPY1(n) VP_LQ(VP_XYZW, 5, 1, (n)), VP_UNOP, VP_NOPS, VP_SQ(VP_XYZW, 5, 3, (n)), VP_UNOP
static const unsigned vp_vu1dump[] = {
	VP_IADDIU(1, 0, 0x400), VP_UNOP,
	VP_IADDIU(3, 0, 0xC0), VP_UNOP,
	VP_NOPS,
	VP_COPY1(0), VP_COPY1(1), VP_COPY1(2), VP_COPY1(3), VP_COPY1(4), VP_COPY1(5), VP_COPY1(6), VP_COPY1(7),
	VP_COPY1(8), VP_COPY1(9), VP_COPY1(10), VP_COPY1(11), VP_COPY1(12), VP_COPY1(13), VP_COPY1(14), VP_COPY1(15),
	VP_COPY1(16), VP_COPY1(17), VP_COPY1(18), VP_COPY1(19), VP_COPY1(20), VP_COPY1(21), VP_COPY1(22), VP_COPY1(23),
	VP_COPY1(24), VP_COPY1(25), VP_COPY1(26), VP_COPY1(27), VP_COPY1(28), VP_COPY1(29), VP_COPY1(30), VP_COPY1(31),
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_END
};

/* 4: RSQRT Q, vf1x, vf2x; WAITQ; STATUS four pairs on into vi1. */
static const unsigned vp_rsqrt[] = {
	VP_RSQRT(1, 0, 2, 0), VP_UNOP,
	VP_WAITQ, VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_FSAND(1, 0xFFF), VP_UNOP,
	VP_NOPS, VP_NOPS,
	VP_END
};

/* 5: does an integer op wait for the VI an ILW loads? DIV 1/1 first,
 * to start with D clear; then DIV 1/0, whose D lands with Q 7 cycles
 * after issue, as a clock; ILW.x vi3 then IADD on the very next pair;
 * STATUS's I/D into vi7 right after. vf1.x = 1, vf2.x = 0, vf3.x = 1;
 * data x = 0x42; vi4 = 0, vi5 = 0x100, vi3 = 7 (the old value). */
static const unsigned vp_ilwdep[] = {
	VP_DIV(1, 0, 3, 0), VP_UNOP,
	VP_WAITQ, VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_DIV(1, 0, 2, 0), VP_UNOP,
	VP_NOPS,
	VP_NOPS,
	VP_ILW(VP_X, 3, 4, 0), VP_UNOP,
	VP_IADD(6, 5, 3), VP_UNOP,
	VP_FSAND(7, 0x030), VP_UNOP,
	VP_WAITQ, VP_UNOP | VP_EBIT,
	VP_NOPS
};
/* control: the same, with IADD vi6, vi5, vi8 (vi8 = 0) */
static const unsigned vp_ilwdep_ctl[] = {
	VP_DIV(1, 0, 3, 0), VP_UNOP,
	VP_WAITQ, VP_UNOP,
	VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS, VP_NOPS,
	VP_DIV(1, 0, 2, 0), VP_UNOP,
	VP_NOPS,
	VP_NOPS,
	VP_ILW(VP_X, 3, 4, 0), VP_UNOP,
	VP_IADD(6, 5, 8), VP_UNOP,
	VP_FSAND(7, 0x030), VP_UNOP,
	VP_WAITQ, VP_UNOP | VP_EBIT,
	VP_NOPS
};

#endif
