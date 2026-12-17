/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include "Common.h"
#include "ps2float.h"

/* Helper Macros */


/* IEEE 754 Values */
#define PosInfinity 0x7f800000
#define NegInfinity 0xff800000
#define posFmax 0x7F7FFFFF
#define negFmax 0xFF7FFFFF


/*	Used in compare function to compensate for differences between IEEE 754 and the FPU.
	Setting it to ~0x00000000 = Compares Exact Value. (comment out this macro for faster Exact Compare method)
	Setting it to ~0x00000001 = Discards the least significant bit when comparing.
	Setting it to ~0x00000003 = Discards the least 2 significant bits when comparing... etc..  */
/* #define comparePrecision ~0x00000001 */

/* Operands */
#define _Ft_         ( ( cpuRegs.code >> 16 ) & 0x1F )
#define _Fs_         ( ( cpuRegs.code >> 11 ) & 0x1F )
#define _Fd_         ( ( cpuRegs.code >>  6 ) & 0x1F )

/* Floats */
#define _FtValf_     fpuRegs.fpr[ _Ft_ ].f
#define _FsValf_     fpuRegs.fpr[ _Fs_ ].f
#define _FdValf_     fpuRegs.fpr[ _Fd_ ].f
#define _FAValf_     fpuRegs.ACC.f

/* U32's */
#define _FtValUl_    fpuRegs.fpr[ _Ft_ ].UL
#define _FsValUl_    fpuRegs.fpr[ _Fs_ ].UL
#define _FdValUl_    fpuRegs.fpr[ _Fd_ ].UL
#define _FAValUl_    fpuRegs.ACC.UL

/* S32's - useful for ensuring sign extension when needed. */
#define _FtValSl_    fpuRegs.fpr[ _Ft_ ].SL
#define _FsValSl_    fpuRegs.fpr[ _Fs_ ].SL
#define _FdValSl_    fpuRegs.fpr[ _Fd_ ].SL
#define _FAValSl_    fpuRegs.ACC.SL

/* FPU Control Reg (FCR31) */
#define _ContVal_    fpuRegs.fprc[ 31 ]

/* FCR31 Flags */
#define FPUflagC	0X00800000
#define FPUflagI	0X00020000
#define FPUflagD	0X00010000
#define FPUflagO	0X00008000
#define FPUflagU	0X00004000
#define FPUflagSI	0X00000040
#define FPUflagSD	0X00000020
#define FPUflagSO	0X00000010
#define FPUflagSU	0X00000008

/* Soft-float variants: flags arrive packed in the high word of the
 * ps2f_* result instead of being recomputed from the stored value. */
static bool checkOverflowUnderflowSoft(u64 res, u32 cFlagsToSet, int oflw)
{
	if ((oflw && (res & PS2F_OF)) || (!oflw && (res & PS2F_UF)))
	{
		_ContVal_ |= (cFlagsToSet);
		return true;
	}
	else if (cFlagsToSet & FPUflagO)
		_ContVal_ &= oflw ? ~FPUflagO : ~FPUflagU;

	return false;
}

static bool checkDivideByZeroInvalidSoft(u64 res, u32 cFlagsToSet1, u32 cFlagsToSet2)
{
	if (res & PS2F_DZ)
	{
		_ContVal_ |= cFlagsToSet1;
		return true;
	}
	else if (res & PS2F_IV)
	{
		_ContVal_ |= cFlagsToSet2;
		return true;
	}

	return false;
}

static __fi u32 fp_max(u32 a, u32 b)
{
	return ((s32)a < 0 && (s32)b < 0) ? pcsx2_min_i(a, b) : pcsx2_max_i(a, b);
}

static __fi u32 fp_min(u32 a, u32 b)
{
	return ((s32)a < 0 && (s32)b < 0) ? pcsx2_max_i(a, b) : pcsx2_min_i(a, b);
}

/*	Checks if Divide by Zero will occur. (z/y = x)
	cFlagsToSet1 = Flags to set if (z != 0)
	cFlagsToSet2 = Flags to set if (z == 0)
	( Denormals are counted as "0" )
*/
static bool checkDivideByZero(u32* xReg, u32 yDivisorReg, u32 zDividendReg, u32 cFlagsToSet1, u32 cFlagsToSet2) {

	if ( (yDivisorReg & 0x7F800000) == 0 ) {
		_ContVal_ |= ( (zDividendReg & 0x7F800000) == 0 ) ? cFlagsToSet2 : cFlagsToSet1;
		/* The PS2's largest float is 0x7fffffff, not the largest IEEE
		 * finite one: its exponent field goes to 255 as an ordinary value
		 * because the format has no infinities. posFmax is the right
		 * constant when clamping something that stays a host float --
		 * which is what the recompiler's g_maxvals is for -- but this
		 * result goes straight to the guest register.
		 *
		 * The x86 soft-float recompiler already had this right: SetMaxValue
		 * in x86/iFPUd.c ORs s_const.pos[0], which is 0x7fffffff. The
		 * native-float paths deliberately use the smaller constant instead
		 * -- g_maxvals in x86/iFPU.c, and the arm64 EmitDivS -- because
		 * there the value stays a host float and 0x7fffffff would read as a
		 * NaN. Those are not the same bug and should not be "fixed".
		 *
		 * ps2f_div already returns the correct value for a zero divisor,
		 * with the divide-by-zero flag set; this shortcut was overwriting
		 * it with the smaller one. Against ps2autotests
		 * tests/cpu/ee_fpu/muldiv.expected that was 27 of 36 on DIV, all
		 * nine misses being zero divisors, while ps2float.c called
		 * directly scores 36. */
		*xReg = ( (yDivisorReg ^ zDividendReg) & 0x80000000 )
		     | PS2F_MAX_FLOATING_POINT_VALUE;
		return true;
	}

	return false;
}

/*	Clears the "Cause Flags" of the Control/Status Reg
	The "EE Core Users Manual" implies that all the Cause flags are cleared every instruction...
	But, the "EE Core Instruction Set Manual" says that only certain Cause Flags are cleared
	for specific instructions... I'm just setting them to clear when the Instruction Set Manual
	says to... (cottonvibes)
*/
#define clearFPUFlags(cFlags) _ContVal_ &= ~(cFlags)

#ifdef comparePrecision
/* This compare discards the least-significant bit(s) in order to solve some rounding issues. */
	#define C_cond_S(cond) {  \
		FPRreg tempA, tempB;  \
		tempA.UL = _FsValUl_ & comparePrecision;  \
		tempB.UL = _FtValUl_ & comparePrecision;  \
		_ContVal_ = ( ( tempA.f ) cond ( tempB.f ) ) ?  \
					( _ContVal_ | FPUflagC ) :  \
					( _ContVal_ & ~FPUflagC );  \
	}
#else
/* Used for Comparing; This compares if the floats are exactly the same. */
	#define C_cond_S(cond) {  \
	   _ContVal_ = (fpuCompareFull(_FsValUl_) cond fpuCompareFull(_FtValUl_)) ?  \
				   ( _ContVal_ | FPUflagC ) :  \
				   ( _ContVal_ & ~FPUflagC );  \
	}
#endif

/* Conditional Branch */
#define BC1(cond)                               \
   if ( ( _ContVal_ & FPUflagC ) cond 0 ) {   \
      intDoBranch( _BranchTarget_ );            \
   }

/* Conditional Branch */
#define BC1L(cond)                              \
   if ( ( _ContVal_ & FPUflagC ) cond 0 ) {   \
      intDoBranch( _BranchTarget_ );            \
   } else cpuRegs.pc += 4;



/* FPU Opcodes */


static __fi float fpuDouble(u32 f)
{
	switch(f & 0x7f800000){
		case 0x0:
			f &= 0x80000000;
			return *(float*)&f;
		case 0x7f800000:
			f = (f & 0x80000000)|0x7f7fffff;
			return *(float*)&f;
		default:
			break;
	}
	return *(float*)&f;
}

/* Total order of PS2 floats as integers: flush denormals, then flip the
 * non-sign bits of negatives so signed integer compares match float
 * compares (equivalent to the old fpuDouble comparison, without FP). */
static s32 fpuCompareFull(u32 f)
{
	if (!(f & 0x7f800000))
		f = 0;
	if (f & 0x80000000)
		f ^= 0x7fffffff;
	return (s32)f;
}

void intABS_S(void) {
	_FdValUl_ = _FsValUl_ & 0x7fffffff;
	clearFPUFlags( FPUflagO | FPUflagU );
}

void intADD_S(void) {
	u64 res = ps2f_add(_FsValUl_, _FtValUl_);
	_FdValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intADDA_S(void) {
	u64 res = ps2f_add(_FsValUl_, _FtValUl_);
	_FAValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intBC1F(void) {
	BC1(==);
}

void intBC1FL(void) {
	BC1L(==); /* Equal to 0 */
}

void intBC1T(void) {
	BC1(!=);
}

void intBC1TL(void) {
	BC1L(!=); /* different from 0 */
}

void intC_EQ(void) {
	C_cond_S(==);
}

void intC_F(void) {
	clearFPUFlags( FPUflagC ); /* clears C regardless */
}

void intC_LE(void) {
	C_cond_S(<=);
}

void intC_LT(void) {
	C_cond_S(<);
}

void intCFC1(void) {
	if (!_Rt_) return;

	/* Only FCR0 and FCR31 exist. The console decodes a single bit of the
	 * register number, so 0-15 all read as FCR0 and 16-31 all read as
	 * FCR31, rather than the others reading zero.
	 *
	 * FCR0 is read out of fprc[0] rather than from a literal. cpuReset in
	 * R5900.c already puts the revision there, and the literal that used
	 * to be here said 0x2E00 where both that initialiser and the console
	 * say 0x00002E30 -- so the right value was sitting in the struct while
	 * this returned a different one. Scored against the Initial: line of
	 * ps2autotests tests/cpu/ee_fpu/fcr.expected, which prints all
	 * thirty-two after reset, that was 1 of 32.
	 *
	 * The FCR31 read drops the always-zero bits and sets the always-one
	 * ones, which recCFC1 in x86/iFPU.c has always done and this had not,
	 * so the two engines disagreed on any value written by CTC1. The mask
	 * is confirmed by the capture: writing 0xffffffff and reading back
	 * gives 0x0183c079, which is exactly (0xffffffff & 0x0083c078) |
	 * 0x01000001.
	 *
	 * Both halves sign-extend into the full 64 bits, as FCR31 always did. */
	if (_Fs_ & 0x10)
		cpuRegs.GPR.r[_Rt_].SD[0] =
			(s32)((fpuRegs.fprc[31] & 0x0083c078u) | 0x01000001u);
	else
		cpuRegs.GPR.r[_Rt_].SD[0] = (s32)fpuRegs.fprc[0];
}

void intCTC1(void) {
	if ( _Fs_ != 31 ) return;
	fpuRegs.fprc[_Fs_] = cpuRegs.GPR.r[_Rt_].UL[0];
}

/* int32 to single, truncated as the EE FPU rounds everything, whatever
 * the host's rounding mode: a host (float) cast rounds to nearest on a
 * host that is not running in round-to-zero (arm64's EE). An int32 never
 * makes a denormal or exponent 255, so no clamp. */
static u32 cvt_s_w(s32 v)
{
	u32 a = v < 0 ? 0u - (u32)v : (u32)v;
	u32 e = 31;
	if (!v)
		return 0;
	if (!(a >> 16)) { a <<= 16; e -= 16; }
	if (!(a >> 24)) { a <<= 8;  e -= 8; }
	if (!(a >> 28)) { a <<= 4;  e -= 4; }
	if (!(a >> 30)) { a <<= 2;  e -= 2; }
	if (!(a >> 31)) { a <<= 1;  e -= 1; }
	return ((u32)v & 0x80000000u) | ((127u + e) << 23) | ((a >> 8) & 0x7FFFFFu);
}

void intCVT_S(void) {
	_FdValUl_ = cvt_s_w(_FsValSl_);
}

void intCVT_W(void) {
	if ( ( _FsValUl_ & 0x7F800000 ) <= 0x4E800000 ) { _FdValSl_ = (s32)_FsValf_; }
	else if ( ( _FsValUl_ & 0x80000000 ) == 0 ) { _FdValUl_ = 0x7fffffff; }
	else { _FdValUl_ = 0x80000000; }
}

void intDIV_S(void) {
	if (checkDivideByZero( &_FdValUl_, _FtValUl_, _FsValUl_, FPUflagD | FPUflagSD, FPUflagI | FPUflagSI)) return;
	/* DIV.S clamps but leaves O/U and SO/SU alone, as both recompilers do. */
	_FdValUl_ = ps2f_raw(ps2f_div(_FsValUl_, _FtValUl_));
}

/*	The Instruction Set manual has an overly complicated way of
	determining the flags that are set. Hopefully this shorter
	method provides a similar outcome and is faster. (cottonvibes)
*/
void intMADD_S(void) {
	u64 res = ps2f_madd(_FAValUl_, _FsValUl_, _FtValUl_, 0);
	_FdValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intMADDA_S(void) {
	u64 res = ps2f_madd(_FAValUl_, _FsValUl_, _FtValUl_, 0);
	_FAValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intMAX_S(void) {
	_FdValUl_  = fp_max( _FsValUl_, _FtValUl_ );
	clearFPUFlags( FPUflagO | FPUflagU );
}

void intMFC1(void) {
	if ( !_Rt_ ) return;
	cpuRegs.GPR.r[_Rt_].SD[0] = _FsValSl_;		/* sign extension into 64bit */
}

void intMIN_S(void) {
	_FdValUl_ = fp_min(_FsValUl_, _FtValUl_);
	clearFPUFlags( FPUflagO | FPUflagU );
}

void intMOV_S(void) {
	_FdValUl_ = _FsValUl_;
}

void intMSUB_S(void) {
	u64 res = ps2f_msub(_FAValUl_, _FsValUl_, _FtValUl_, 0);
	_FdValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intMSUBA_S(void) {
	u64 res = ps2f_msub(_FAValUl_, _FsValUl_, _FtValUl_, 0);
	_FAValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intMTC1(void) {
	_FsValUl_ = cpuRegs.GPR.r[_Rt_].UL[0];
}

void intMUL_S(void) {
	u64 res = ps2f_mul(_FsValUl_, _FtValUl_);
	_FdValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intMULA_S(void) {
	u64 res = ps2f_mul(_FsValUl_, _FtValUl_);
	_FAValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intNEG_S(void) {
	_FdValUl_  = (_FsValUl_ ^ 0x80000000);
	clearFPUFlags( FPUflagO | FPUflagU );
}

void intRSQRT_S(void) {
	const u32 ft = _FtValUl_;
	u64 res;
	clearFPUFlags(FPUflagD | FPUflagI);

	res = ps2f_rsqrt(_FsValUl_, ft);
	_FdValUl_ = ps2f_raw(res);
	/* ps2f_rsqrt drops Ft's sign before the sqrt, so a negative Ft, -0
	 * included, raises I here, beside a zero divide's D (PCSX2/pcsx2
	 * 6d05c7e; the x86 recompilers' rule). O/U stay untouched, as in
	 * both recompilers. */
	if (ft & 0x80000000)
		_ContVal_ |= FPUflagI | FPUflagSI;
	checkDivideByZeroInvalidSoft(res, FPUflagD | FPUflagSD, FPUflagI | FPUflagSI);
}

void intSQRT_S(void) {
	u64 res;
	clearFPUFlags(FPUflagI | FPUflagD);

	res = ps2f_sqrt(_FtValUl_);
	_FdValUl_ = ps2f_raw(res);
	if (checkDivideByZeroInvalidSoft(res, FPUflagD | FPUflagSD, FPUflagI | FPUflagSI)) return;
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intSUB_S(void) {
	u64 res = ps2f_sub(_FsValUl_, _FtValUl_);
	_FdValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}

void intSUBA_S(void) {
	u64 res = ps2f_sub(_FsValUl_, _FtValUl_);
	_FAValUl_ = ps2f_raw(res);
	if (checkOverflowUnderflowSoft(res, FPUflagO | FPUflagSO, 1)) return;
	checkOverflowUnderflowSoft(res, FPUflagU | FPUflagSU, 0);
}



/* COP1 (FPU)  Load/Store Instructions */

/* These are actually EE opcodes but since they're related to FPU registers and such they */
/* seem more appropriately located here. */

void intLWC1(void) {
	u32 addr = cpuRegs.GPR.r[_Rs_].UL[0] + (s16)(cpuRegs.code & 0xffff);	/* force sign extension to 32bit */
	if (addr & 0x00000003) return;  /* Should signal an exception? */
	fpuRegs.fpr[_Rt_].UL = memRead32(addr);
}

void intSWC1(void) {
	u32 addr = cpuRegs.GPR.r[_Rs_].UL[0] + (s16)(cpuRegs.code & 0xffff);	/* force sign extension to 32bit */
	if (addr & 0x00000003) return;  /* Should signal an exception? */
	memWrite32(addr, fpuRegs.fpr[_Rt_].UL);
}
