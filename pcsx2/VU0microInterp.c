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

#include <string.h>

#include "Common.h"
#include "common/Pcsx2Defs.h"

#include "VUmicro.h"
#include "ps2/HwInternal.h"
#include "HotConfig.h"

static void _vu0ExecUpper(VURegs* VU, u32* ptr)
{
	VU->code = ptr[1];
	VU0_UPPER_OPCODE[VU->code & 0x3f]();
}

static void _vu0ExecLower(VURegs* VU, u32* ptr)
{
	VU->code = ptr[0];
	VU0_LOWER_OPCODE[VU->code >> 25]();
}

static void _vu0Exec(VURegs* VU)
{
	_VURegsNum lregs;
	_VURegsNum uregs;
	u64 cyclesBeforeOp;
	u32* ptr = (u32*)&VU->Micro[VU->VI[REG_TPC].UL];
	VU->VI[REG_TPC].UL += 8;

	if (ptr[1] & 0x40000000) /* E flag */
	{
		VU->ebit = 2;
	}
	if (ptr[1] & 0x20000000 && VU == &vuRegs[0]) /* M flag */
	{
		VU->flags |= VUFLAG_MFLAGSET;
	}
	if (ptr[1] & 0x10000000) /* D flag */
	{
		if (vuRegs[0].VI[REG_FBRST].UL & 0x4)
		{
			vuRegs[0].VI[REG_VPU_STAT].UL |= 0x2;
			hwIntcIrq(INTC_VU0);
			VU->ebit = 1;
		}
	}
	if (ptr[1] & 0x08000000) /* T flag */
	{
		if (vuRegs[0].VI[REG_FBRST].UL & 0x8)
		{
			vuRegs[0].VI[REG_VPU_STAT].UL |= 0x4;
			hwIntcIrq(INTC_VU0);
			VU->ebit = 1;
		}
	}

	VU->code = ptr[1];
	VU0regs_UPPER_OPCODE[VU->code & 0x3f](&uregs);

	cyclesBeforeOp = vuRegs[0].cycle - 1;

	_vuTestUpperStalls(VU, &uregs);

	/* check upper flags */
	if (ptr[1] & 0x80000000) /* I flag */
	{
		_vuTestPipes(VU);

		if (VU->VIBackupCycles > 0)
			VU->VIBackupCycles -= pcsx2_min_i((u8)(vuRegs[0].cycle - cyclesBeforeOp), VU->VIBackupCycles);

		_vu0ExecUpper(VU, ptr);

		VU->VI[REG_I].UL = ptr[0];
		memset(&lregs, 0, sizeof(lregs));
	}
	else
	{
		VECTOR _VF;
		VECTOR _VFc;
		REG_VI _VI;
		REG_VI _VIc;
		int vfreg = 0;
		int vireg = 0;

		VU->code = ptr[0];
		lregs.cycles = 0;
		VU0regs_LOWER_OPCODE[VU->code >> 25](&lregs);
		_vuTestLowerStalls(VU, &lregs);

		_vuTestPipes(VU);
		if (VU->VIBackupCycles > 0)
			VU->VIBackupCycles -= pcsx2_min_i((u8)(vuRegs[0].cycle - cyclesBeforeOp), VU->VIBackupCycles);

		/* Upper and lower writing the same VF (or CLIP): the lower op
		 * still runs -- its VI increment, R step, store and flag work
		 * all happen -- and only its write to that register is lost to
		 * the upper's, as microVU has it (noWriteVF). It reads the
		 * register as it was before the upper op, like any lower read
		 * of what the upper writes. */
		if (uregs.VFwrite)
		{
			if (lregs.VFwrite == uregs.VFwrite ||
				lregs.VFread0 == uregs.VFwrite ||
				lregs.VFread1 == uregs.VFwrite)
			{
				_VF = VU->VF[uregs.VFwrite];
				vfreg = uregs.VFwrite;
			}
		}
		if (uregs.VIwrite & (1 << REG_CLIP_FLAG))
		{
			if (lregs.VIwrite & (1 << REG_CLIP_FLAG) || lregs.VIread & (1 << REG_CLIP_FLAG))
			{
				_VI = VU->VI[REG_CLIP_FLAG];
				vireg = REG_CLIP_FLAG;
			}
		}

		_vu0ExecUpper(VU, ptr);

		if (vfreg)
		{
			_VFc = VU->VF[vfreg];
			VU->VF[vfreg] = _VF;
		}
		if (vireg)
		{
			_VIc = VU->VI[vireg];
			VU->VI[vireg] = _VI;
		}

		_vu0ExecLower(VU, ptr);

		if (vfreg)
		{
			VU->VF[vfreg] = _VFc;
		}
		if (vireg)
		{
			VU->VI[vireg] = _VIc;
		}
	}

	if (uregs.pipe == VUPIPE_FMAC || lregs.pipe == VUPIPE_FMAC)
		_vuClearFMAC(VU);

	_vuAddUpperStalls(VU, &uregs);
	_vuAddLowerStalls(VU, &lregs);

	if (VU->branch > 0)
	{
		if (VU->branch-- == 1)
		{
			VU->VI[REG_TPC].UL = VU->branchpc;

			if (VU->takedelaybranch)
			{
				VU->branch = 1;
				VU->branchpc = VU->delaybranchpc;
				VU->takedelaybranch = false;
			}
		}
	}

	if (VU->ebit > 0)
	{
		if (VU->ebit-- == 1)
		{
			VU->VIBackupCycles = 0;
			_vuFlushAll(VU);
			vuRegs[0].VI[REG_VPU_STAT].UL &= ~0x1; /* E flag */
			vif0Regs.stat.VEW = false;
		}
	}

	/* Progress the write position of the FMAC pipeline by one place */
	if (uregs.pipe == VUPIPE_FMAC || lregs.pipe == VUPIPE_FMAC)
		VU->fmacwritepos = (VU->fmacwritepos + 1) & 3;
}

void vu0Exec(VURegs* VU)
{
	vuRegs[0].VI[REG_TPC].UL &= VU0_PROGMASK;
	VU->cycle++;
	_vu0Exec(VU);
}

/* -------------------------------------------------------------------------------------- */
/* VU0microInterpreter */
/* -------------------------------------------------------------------------------------- */

static void interp_vu0_reset(void)
{
	vuRegs[0].fmacwritepos = 0;
	vuRegs[0].fmacreadpos = 0;
	vuRegs[0].fmaccount = 0;
	vuRegs[0].ialuwritepos = 0;
	vuRegs[0].ialureadpos = 0;
	vuRegs[0].ialucount = 0;
}
static void interp_vu0_set_start_pc(u32 startPC)
{
	vuRegs[0].start_pc = startPC;
}

static void interp_vu0_execute(u32 cycles)
{
	const u64 fpcr = emu_fpcr_set_vu(0);
	const int cycle_rate = emu_hot_ee_cycle_rate;
	u64 startcycles;

	vuRegs[0].VI[REG_TPC].UL <<= 3;
	vuRegs[0].flags &= ~VUFLAG_MFLAGSET;
	startcycles = vuRegs[0].cycle;
	while ((vuRegs[0].cycle - startcycles) < cycles)
	{
		if (!(vuRegs[0].VI[REG_VPU_STAT].UL & 0x1))
		{
			/* Branches advance the PC to the new location if there was a branch in the E-Bit delay slot */
			if (vuRegs[0].branch)
			{
				vuRegs[0].VI[REG_TPC].UL = vuRegs[0].branchpc;
				vuRegs[0].branch = 0;
			}
			break;
		}
		if (vuRegs[0].flags & VUFLAG_MFLAGSET)
			break;

		vu0Exec(&vuRegs[0]);
	}

	vuRegs[0].VI[REG_TPC].UL >>= 3;

	if (cycle_rate != 0 && (!emu_config_vusync_hack() || cycle_rate < 0))
	{
		u64 cycle_change = vuRegs[0].cycle - startcycles;
		vuRegs[0].cycle -= cycle_change;
		switch (pcsx2_min_i(cycle_rate, (int)cycle_change))
		{
			case -3: /* 50% */
				cycle_change *= 2.0f;
				break;
			case -2: /* 60% */
				cycle_change *= 1.6666667f;
				break;
			case -1: /* 75% */
				cycle_change *= 1.3333333f;
				break;
			case 1: /* 130% */
				cycle_change /= 1.3f;
				break;
			case 2: /* 180% */
				cycle_change /= 1.8f;
				break;
			case 3: /* 300% */
				cycle_change /= 3.0f;
				break;
			default:
				break;
		}
		vuRegs[0].cycle += cycle_change;
	}

	vuRegs[0].nextBlockCycles = (vuRegs[0].cycle - cpuRegs.cycle) + 1;
	emu_fpcr_restore(fpcr);
}

static void interp_vu0_shutdown(void) {}
static void interp_vu0_clear(u32 addr, u32 size) { (void)addr; (void)size; }

const struct VUmicroCpu vucpu_interp_vu0 =
{
	0,                          /* idx */
	1,                          /* is_interpreter */
	interp_vu0_shutdown,
	interp_vu0_reset,
	interp_vu0_set_start_pc,
	interp_vu0_execute,
	interp_vu0_clear,
	NULL                        /* ResumeXGkick */
};
