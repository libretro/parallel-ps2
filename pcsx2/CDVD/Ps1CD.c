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

#include <stdlib.h>
#include <string.h>


#include "../R3000A.h"
#include "../Common.h"

#include "Ps1CD.h"
#include "CDVD.h"
#include "../IopHw.h"
#include "../IopDma.h"

/* THIS ALL IS FOR THE CDROM REGISTERS HANDLING */

enum cdrom_registers
{
	CdlSync = 0,
	CdlNop = 1,
	CdlSetloc = 2,
	CdlPlay = 3,
	CdlForward = 4,
	CdlBackward = 5,
	CdlReadN = 6,
	CdlStandby = 7,
	CdlStop = 8,
	CdlPause = 9,
	CdlInit = 10,
	CdlMute = 11,
	CdlDemute = 12,
	CdlSetfilter = 13,
	CdlSetmode = 14,
	CdlGetparam = 15,
	CdlGetlocL = 16,
	CdlGetlocP = 17,
	Cdl18 = 18,
	CdlGetTN = 19,
	CdlGetTD = 20,
	CdlSeekL = 21,
	CdlSeekP = 22,
	CdlTest = 25,
	CdlID = 26,
	CdlReadS = 27,
	CdlReset = 28,
	CdlReadToc = 30,
	AUTOPAUSE = 249,
	READ_ACK = 250,
	READ = 251,
	REPPLAY_ACK = 252,
	REPPLAY = 253,
	ASYNC = 254
	/* don't set 255, it's reserved */
};

cdrStruct cdr;

u8 Test20[] = {0x98, 0x06, 0x10, 0xC3};
u8 Test22[] = {0x66, 0x6F, 0x72, 0x20, 0x45, 0x75, 0x72, 0x6F};
u8 Test23[] = {0x43, 0x58, 0x44, 0x32, 0x39, 0x34, 0x30, 0x51};

/* backported from PCSXR */
/* cdr.Stat: */
#define NoIntr 0
#define DataReady 1
#define Complete 2
#define Acknowledge 3
#define DataEnd 4
#define DiskError 5

/* Modes flags */
#define MODE_INIT (0 << 0)      /* Init sets mode 00h or not all bits cleared */
#define MODE_SPEED (1 << 7)     /* 0x80 */
#define MODE_STRSND (1 << 6)    /* 0x40 ADPCM on/off */
#define MODE_SIZE_2340 (1 << 5) /* 0x20 */
#define MODE_SIZE_2328 (1 << 4) /* 0x10 */
#define MODE_SIZE_2048 (0 << 4) /* 0x00 */
#define MODE_SF (1 << 3)        /* 0x08 channel on/off */
#define MODE_REPORT (1 << 2)    /* 0x04 */
#define MODE_AUTOPAUSE (1 << 1) /* 0x02 */
#define MODE_CDDA (1 << 0)      /* 0x01 */

/* Status flags, to go on cdr.StatP */
#define STATUS_PLAY (1 << 7)      /* 0x80 */
#define STATUS_SEEK (1 << 6)      /* 0x40 */
#define STATUS_READ (1 << 5)      /* 0x20 */
#define STATUS_SHELLOPEN (1 << 4) /* 0x10 */
#define STATUS_IDERROR (1 << 3)  /* 0x08 */
#define STATUS_SEEKERROR (1 << 2)  /* 0x04 */
#define STATUS_ROTATING (1 << 1)  /* 0x02 */
#define STATUS_ERROR (1 << 0)     /* 0x01 */

/* Errors */
#define ERROR_NOTREADY (1 << 7)   /* 0x80 */
#define ERROR_INVALIDCMD (1 << 6) /* 0x40 */
#define ERROR_INVALIDARG (1 << 5) /* 0x20 */

/* 1x = 75 sectors per second */
/* PSXCLK = 1 sec in the ps */
/* so (PSXCLK / 75) / BIAS = cdr read time (linuzappz) */
static u32 cdReadTime; /* = ((PSXCLK / 75) / BIAS); */

#define CDR_INT(eCycle) PSX_INT(IopEvt_Cdrom, eCycle)
#define CDREAD_INT(eCycle) PSX_INT(IopEvt_CdromRead, eCycle)

static const uint shortSectorSeekReadDelay = 1000; /* delay for reads/seeks that may or may not have a seek action preceeding it */
static uint sectorSeekReadDelay = 0x800;    /* for calculated seek delays */

static void AddIrqQueue(u8 irq, u32 ecycle);

static INLINE void StartReading(u32 type)
{
	cdr.Reading = type;
	/* Read's retry. If there's a status error clear and try, try again */
	cdr.StatP &= ~STATUS_ERROR;
	cdr.FirstSector = 1;
	cdr.Readed = 0xff;
	cdr.TransferRemaining = 0;
	AddIrqQueue(READ_ACK, sectorSeekReadDelay);
	sectorSeekReadDelay = shortSectorSeekReadDelay;
}

static INLINE void StopReading(void)
{
	if (cdr.Reading)
	{
		cdr.Reading = 0;
		psxRegs.interrupt &= ~(1 << IopEvt_CdromRead);
	}
}

static INLINE void StopCdda(void)
{
	if (cdr.Play)
	{
		cdr.StatP &= ~STATUS_PLAY;
		cdr.Play = 0;
	}
}

static INLINE void SetResultSize(u8 size)
{
	cdr.ResultP = 0;
	cdr.ResultC = size;
	cdr.ResultReady = 1;
}

static void ReadTrack(void)
{
	cdr.Prev[0] = itob(cdr.SetSector[0]);
	cdr.Prev[1] = itob(cdr.SetSector[1]);
	cdr.Prev[2] = itob(cdr.SetSector[2]);
	cdr.TrackRequested = (u32)msf_to_lsn(cdr.SetSector) + 1u;
	cdr.RErr = DoCDVDreadTrack(msf_to_lsn(cdr.SetSector), CDVD_MODE_2340);
}

static void AddIrqQueue(u8 irq, u32 ecycle)
{
	cdr.Irq = irq;
	if (cdr.Stat)
		cdr.eCycle = ecycle;
	else
	{
		CDR_INT(ecycle);
	}
}

void cdrInterrupt(void)
{
	cdvdTD trackInfo;
	int i;
	u8 Irq = cdr.Irq;

	if (cdr.Stat)
	{
		CDR_INT(0x800);
		return;
	}

	cdr.Irq = 0xff;
	cdr.Ctrl &= ~0x80;

	switch (Irq)
	{
		case CdlSync:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlNop:
			SetResultSize(1);
			cdr.StatP &= ~STATUS_SHELLOPEN;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlSetloc:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlPlay:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			cdr.StatP |= STATUS_ROTATING | STATUS_PLAY;
			break;

		case CdlForward:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlBackward:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlStandby:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			if (cdr.StatP & STATUS_ROTATING)
			{
				cdr.StatP |= ERROR_INVALIDARG;
			}
			else
			{
				cdr.StatP |= STATUS_ROTATING;
			}
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlStop:
			cdr.CmdProcess = 0;
			SetResultSize(1);
			cdr.StatP &= ~STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			/* cdr.Stat = Acknowledge; */
			break;

		case CdlPause:
			SetResultSize(1);
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlPause + 0x20, 0x800);
			break;

		case CdlPause + 0x20:
			SetResultSize(1);
			cdr.StatP &= ~STATUS_READ;
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlInit:
			SetResultSize(1);
			cdr.StatP = STATUS_ROTATING;
			cdr.Mode |= MODE_INIT;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlInit + 0x20, 0x800);
			break;

		case CdlInit + 0x20:
			SetResultSize(1);
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			cdr.Init = 1;
			break;

		case CdlMute:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlDemute:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlSetfilter:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlSetmode:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlGetparam:
			SetResultSize(6);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Result[1] = cdr.Mode;
			cdr.Result[2] = cdr.File;
			cdr.Result[3] = cdr.Channel;
			cdr.Result[4] = 0;
			cdr.Result[5] = 0;
			cdr.Stat = Acknowledge;
			break;

		case CdlGetlocL:
			SetResultSize(8);
			for (i = 0; i < 8; i++)
				cdr.Result[i] = cdr.Transfer[i];
			cdr.Stat = Acknowledge;
			break;

		case CdlGetlocP:
			SetResultSize(8);
			cdr.Result[0] = 1;
			cdr.Result[1] = 1;
			cdr.Result[2] = cdr.Prev[0];
			cdr.Result[3] = itob((btoi(cdr.Prev[1])) - 2);
			cdr.Result[4] = cdr.Prev[2];
			cdr.Result[5] = cdr.Prev[0];
			cdr.Result[6] = cdr.Prev[1];
			cdr.Result[7] = cdr.Prev[2];
			cdr.Stat = Acknowledge;
			break;

		case CdlGetTN:
			cdr.CmdProcess = 0;
			SetResultSize(3);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			if (CDVD->getTN(&cdr.ResultTN) == -1)
			{
				cdr.Stat = DiskError;
				cdr.Result[0] |= 0x01;
			}
			else
			{
				cdr.Stat = Acknowledge;
				cdr.Result[1] = itob(cdr.ResultTN.strack);
				cdr.Result[2] = itob(cdr.ResultTN.etrack);
			}
			break;

		case CdlGetTD:
			cdr.CmdProcess = 0;
			cdr.Track = btoi(cdr.Param[0]);
			SetResultSize(4);
			cdr.StatP |= STATUS_ROTATING;
			if (CDVD->getTD(cdr.Track, &trackInfo) == -1)
			{
				cdr.Stat = DiskError;
				cdr.Result[0] |= 0x01;
			}
			else
			{
				lsn_to_msf(cdr.ResultTD, trackInfo.lsn);
				cdr.Stat = Acknowledge;
				cdr.Result[0] = cdr.StatP;
				cdr.Result[1] = cdr.ResultTD[2];
				cdr.Result[2] = cdr.ResultTD[1];
				cdr.Result[3] = cdr.ResultTD[0];
			}
			break;

		case CdlSeekL:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlSeekL + 0x20, 0x800);
			break;

		case CdlSeekL + 0x20:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlSeekP:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlSeekP + 0x20, 0x800);
			break;

		case CdlSeekP + 0x20:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case CdlTest:
			cdr.Stat = Acknowledge;
			switch (cdr.Param[0])
			{
				case 0x20: /* System Controller ROM Version */
					SetResultSize(4);
					*(int*)cdr.Result = *(int*)Test20;
					break;

				case 0x22:
					SetResultSize(8);
					*(int*)cdr.Result = *(int*)Test22;
					break;

				case 0x23:
				case 0x24:
					SetResultSize(8);
					*(int*)cdr.Result = *(int*)Test23;
					break;
			}
			break;

		case CdlID:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlID + 0x20, 0x800);
			break;

		case CdlID + 0x20:
			SetResultSize(8);
			cdr.Result[0] = 0x00; /* 0x08 and cdr.Result[1]|0x10 : audio cd, enters cd player */
			cdr.Result[1] = 0x00; /* 0x80 leads to the menu in the bios, else loads CD */

			cdr.Result[1] |= 0x80;
			cdr.Result[2]  = 0x00;
			cdr.Result[3]  = 0x00;
			memcpy(&cdr.Result[4], "PCSX", 4);
			cdr.Stat = Complete;
			break;

		case CdlReset:
			SetResultSize(1);
			cdr.StatP = STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			break;

		case CdlReadToc:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;
			AddIrqQueue(CdlReadToc + 0x20, 0x800);
			break;

		case CdlReadToc + 0x20:
			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Complete;
			break;

		case AUTOPAUSE:
			cdr.OCUP = 0;
			AddIrqQueue(CdlPause, 0x400);
			break;

		case READ_ACK:
			if (!cdr.Reading)
				return;

			SetResultSize(1);
			cdr.StatP |= STATUS_ROTATING;
			cdr.Result[0] = cdr.StatP;
			cdr.Stat = Acknowledge;

			ReadTrack();

			CDREAD_INT((cdr.Mode & 0x80) ? (cdReadTime / 2) : cdReadTime);

			break;

		case REPPLAY_ACK:
			cdr.Stat = Acknowledge;
			cdr.Result[0] = cdr.StatP;
			SetResultSize(1);
			AddIrqQueue(REPPLAY, cdReadTime);
			break;

		case REPPLAY:
			break;

		case 0xff:
			return;

		default:
			cdr.Stat = Complete;
			break;
	}

	if (cdr.Stat != NoIntr && cdr.Reg2 != 0x18)
		psxHu32(0x1070) |= 0x4;
}

void cdrReadInterrupt(void)
{
	if (!cdr.Reading)
		return;

	if (cdr.Stat)
	{                          /* CDR_LOG_I("cdrom: read stat hack %02x %x\n", cdr.Irq, cdr.Stat); */
		CDREAD_INT(0x800 * 4); /* * 4 reduces dma3 errors lots here */
		return;
	}

	cdr.OCUP = 1;
	SetResultSize(1);
	cdr.StatP &= ~STATUS_SEEK;
	cdr.StatP |= STATUS_READ;
	cdr.Result[0] = cdr.StatP;

	if (cdr.RErr == 0)
	{
		while ((cdr.RErr = DoCDVDgetBuffer(cdr.Transfer)), cdr.RErr == -2) { }
	}

	if (cdr.RErr == -1)
	{
		memset(cdr.Transfer, 0, sizeof(cdr.Transfer));
		cdr.TransferRemaining = 0;
		cdr.Stat   = DiskError;
		cdr.StatP |= STATUS_ERROR;
		cdr.Result[0] = cdr.StatP;
		ReadTrack();
		CDREAD_INT((cdr.Mode & 0x80) ? (cdReadTime / 2) : cdReadTime);
		return;
	}

	cdr.Stat = DataReady;

	cdr.SetSector[2]++;

	if (cdr.SetSector[2] == 75)
	{
		cdr.SetSector[2] = 0;
		cdr.SetSector[1]++;
		if (cdr.SetSector[1] == 60)
		{
			cdr.SetSector[1] = 0;
			cdr.SetSector[0]++;
		}
	}

	cdr.Readed = 0;
	cdr.TransferRemaining = 0;

	if ((cdr.Transfer[4 + 2] & 0x80) && (cdr.Mode & 0x2))
	{ /* EOF */
		AddIrqQueue(CdlPause, 0x800);
	}
	else
	{
		ReadTrack();
		CDREAD_INT((cdr.Mode & 0x80) ? (cdReadTime / 2) : cdReadTime);
	}

	psxHu32(0x1070) |= 0x4;
	return;
}

/*
cdrRead0:
	bit 0 - 0 REG1 command send / 1 REG1 data read
	bit 1 - 0 data transfer finish / 1 data transfer ready/in progress
	bit 2 - unknown
	bit 3 - unknown
	bit 4 - unknown
	bit 5 - 1 result ready
	bit 6 - 1 dma ready
	bit 7 - 1 command being processed
*/

u8 cdrRead0(void)
{
	if (cdr.ResultReady)
		cdr.Ctrl |= 0x20;
	else
		cdr.Ctrl &= ~0x20;

	if (cdr.OCUP)
		cdr.Ctrl |= 0x40;
	else
		cdr.Ctrl &= ~0x40;

	/* what means the 0x10 and the 0x08 bits? i only saw it used by the bios */
	cdr.Ctrl |= 0x18;

	return psxHu8(0x1800) = cdr.Ctrl;
}

/*
cdrWrite0:
	0 - to send a command / 1 - to get the result
*/

void cdrWrite0(u8 rt)
{
	cdr.Ctrl = rt | (cdr.Ctrl & ~0x3);

	if (rt == 0)
	{
		cdr.ParamP = 0;
		cdr.ParamC = 0;
		cdr.ResultReady = 0;
	}
}

/* One sector's time at single speed, 75 a second: the read interrupts
 * halve it for double speed (Setmode bit 7). The PS2 drive's own speed
 * for the disc, up to 24x, has no part in a PS1 game's reads. */
void setPs1CDVDSpeed(void)
{
	cdReadTime = PSXCLK / 75;
}

/* After a state's IOP registers are loaded. The IOP's clock is not in a
 * state: it is the PS2's until the EE switches the IOP to its PS1 mode
 * (Hw.c, SBUS F240), which also sets a sector's time from it. A state
 * taken in PS1 mode and loaded into a machine that had not made that
 * switch - a fresh one - ran on with the PS2's clock and the reset
 * drive's sector time, a tenth of the real one: the disc was read ten
 * times too fast, and a movie ran ahead. ICFG's bit 3 is
 * how the IOP's side knows the mode (R3000AInterpreter.c). */
void cdrStateLoaded(void)
{
	if (psxHu32(HW_ICFG) & (1 << 3))
	{
		PSXCLK = 33868800;
		setPs1CDVDSpeed();
	}
	else
	{
		PSXCLK     = 36864000;
		cdReadTime = (PSXCLK / 1757) * BIAS;
	}
}

u8 cdrRead1(void)
{
	if (cdr.ResultReady && cdr.Ctrl & 0x1)
	{
		psxHu8(0x1801) = cdr.Result[cdr.ResultP++];
		if (cdr.ResultP == cdr.ResultC)
			cdr.ResultReady = 0;
	}
	else
		psxHu8(0x1801) = 0;

	return psxHu8(0x1801);
}

void cdrWrite1(u8 rt)
{
	int i;

	cdr.Cmd = rt;
	cdr.OCUP = 0;

	if (cdr.Ctrl & 0x1)
		return;

	switch (cdr.Cmd)
	{
		case CdlSync:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlNop:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlSetloc:
			{
				/* StopReading(); */
				/* Setloc is memorizing the wanted target, and marks it as unprocessed, and has no other effect */
				/* (it doesn't start reading or seeking, and doesn't interrupt or redirect any active reads). */
				/* But it does set the seek target. This is used to set the target then seperately start the seek after setloc */
				int oldSector = msf_to_lsn(cdr.SetSector);
				int newSector;
				for (i = 0; i < 3; i++)
					cdr.SetSector[i] = btoi(cdr.Param[i]);
				cdr.SetSector[3] = 0;
				if ((cdr.SetSector[0] | cdr.SetSector[1] | cdr.SetSector[2]) == 0)
					*(u32*)cdr.SetSector = *(u32*)cdr.SetSectorSeek;
				newSector = msf_to_lsn(cdr.SetSector);

				/* sectorSeekReadDelay should lead to sensible random seek results in QA (Aging Disk) test */
				sectorSeekReadDelay = abs(newSector - oldSector) * 100;
				if (sectorSeekReadDelay < shortSectorSeekReadDelay)
					sectorSeekReadDelay = shortSectorSeekReadDelay;

				cdr.Ctrl |= 0x80;
				cdr.Stat = NoIntr;
				cdr.SetlocPending = 1;
				AddIrqQueue(cdr.Cmd, 0x800); /* the seek delay occurs on the next read / seek command (CdlReadS, CdlSeekL, etc) */
			}
			break;
		case CdlPlay:
			if (cdr.SetlocPending)
			{
				memcpy(cdr.SetSectorSeek, cdr.SetSector, 4);
				cdr.SetlocPending = 0;
			}
			cdr.Play = 1;
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			/* Play is almost identical to CdlReadS, believe it or not. The main difference is that this does not trigger a completed read IRQ */
			StartReading(2);
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlForward:
			if (cdr.CurTrack < 0xaa)
				cdr.CurTrack++;
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlBackward:
			if (cdr.CurTrack > 1)
				cdr.CurTrack--;
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlReadN:
			cdr.Irq = 0;
			StopReading();
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			StartReading(1);
			break;

		case CdlStandby:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlStop:
			StopCdda();
			StopReading();
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlPause:
			StopCdda();
			StopReading();
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x40000);
			break;

		case CdlReset:
		case CdlInit:
			StopCdda();
			StopReading();
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlMute:
			cdr.Muted = 0;
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlDemute:
			cdr.Muted = 1;
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlSetfilter:
			cdr.File = cdr.Param[0];
			cdr.Channel = cdr.Param[1];
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlSetmode:
			cdr.Mode = cdr.Param[0];
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			if (cdr.Mode & MODE_CDDA)
			{
				StopCdda();
				cdvd.DiscType = CDVD_TYPE_PSCDDA;
			}

			setPs1CDVDSpeed();
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlGetparam:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlGetlocL:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlGetlocP:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlGetTN:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlGetTD:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlSeekL:
			((u32*)cdr.SetSectorSeek)[0] = ((u32*)cdr.SetSector)[0];
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;

			AddIrqQueue(cdr.Cmd, sectorSeekReadDelay);
			sectorSeekReadDelay = shortSectorSeekReadDelay;
			break;

		case CdlSeekP:
			((u32*)cdr.SetSectorSeek)[0] = ((u32*)cdr.SetSector)[0];
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;

			AddIrqQueue(cdr.Cmd, sectorSeekReadDelay);
			sectorSeekReadDelay = shortSectorSeekReadDelay;
			break;

		case CdlTest:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlID:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		case CdlReadS:
			cdr.Irq = 0;
			StopReading();
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			StartReading(2);
			break;

		case CdlReadToc:
			cdr.Ctrl |= 0x80;
			cdr.Stat = NoIntr;
			AddIrqQueue(cdr.Cmd, 0x800);
			break;

		default:
			return;
	}
	if (cdr.Stat != NoIntr)
		iopIntcIrq(2);
}

/* The part of a sector a read hands over, by Setmode bits 4-5: the
 * 2048 data bytes or the 2328 after the subheader, both past the 12 of
 * header and subheader, or all 2340 (Transfer holds the sector without
 * its sync) */
static u32 cdr_transfer_start(int mode)
{
	return (mode & 0x20) ? 0u : 12u;
}

static u32 cdr_transfer_length(int mode)
{
	switch (mode & 0x30)
	{
		case 0x00:
			return 2048;
		case 0x10:
			return 2328;
		default:
			return 2340;
	}
}

u8 cdrRead2(void)
{
	/* (nothing latched, or the sector read out: zero, not what lies
	 * past it) */
	if (cdr.Readed == 0 || cdr.TransferRemaining == 0)
		return 0;

	cdr.TransferRemaining--;
	return *cdr.pTransfer++;
}

void cdrWrite2(u8 rt)
{
	if (cdr.Ctrl & 0x1)
	{
		switch (rt)
		{
			case 0x07:
				cdr.ParamP = 0;
				cdr.ParamC = 0;
				cdr.ResultReady = 0;
				cdr.Ctrl = 0;
				break;

			default:
				cdr.Reg2 = rt;
				break;
		}
	}
	else
	{
		if (!(cdr.Ctrl & 0x1) && cdr.ParamP < 8)
		{
			cdr.Param[cdr.ParamP++] = rt;
			cdr.ParamC++;
		}
	}
}

u8 cdrRead3(void)
{
	if (cdr.Stat)
	{
		if (cdr.Ctrl & 0x1)
			psxHu8(0x1803) = cdr.Stat | 0xE0;
		else
			psxHu8(0x1803) = 0xff;
	}
	else
		psxHu8(0x1803) = 0;

	return psxHu8(0x1803);
}

void cdrWrite3(u8 rt)
{
	if (rt == 0x07 && cdr.Ctrl & 0x1)
	{
		cdr.Stat = 0;

		if (cdr.Irq == 0xff)
		{
			cdr.Irq = 0;
			return;
		}
		if (cdr.Irq)
		{
			CDR_INT(cdr.eCycle);
		}
		return;
	}

	if (rt == 0x80 && !(cdr.Ctrl & 0x1) && cdr.Readed == 0)
	{
		cdr.Readed = 1;
		cdr.pTransfer = cdr.Transfer;

		cdr.pTransfer        += cdr_transfer_start(cdr.Mode);
		cdr.TransferRemaining = cdr_transfer_length(cdr.Mode);
	}
}

void psxDma3(u32 madr, u32 bcr, u32 chcr)
{
	u32 cdsize;

	switch (chcr)
	{
		case 0x11000000:
		case 0x11400100:
			if (cdr.Readed == 0)
				break;

			/* No more than the sector has left, and none of it past
			 * the end of IOP memory */
			cdsize = (bcr & 0xffff) * 4;
			if (cdsize > cdr.TransferRemaining)
				cdsize = cdr.TransferRemaining;
			if (cdsize > ps2_exposed_iop_ram - (madr & (ps2_exposed_iop_ram - 1)))
				cdsize = ps2_exposed_iop_ram - (madr & (ps2_exposed_iop_ram - 1));
			if (cdsize != 0)
			{
				memcpy(&iopMem->Main[madr & (ps2_exposed_iop_ram - 1)], cdr.pTransfer, cdsize);
				psxCpu->Clear(madr, cdsize / 4);
				cdr.pTransfer         += cdsize;
				cdr.TransferRemaining -= cdsize;
			}

			break;
		case 0x41000200:
			if (HW_DMA3_BCR_H16 == 0)
				break;

			if (cdvd.WaitingDMA)
			{
				PSX_INT(IopEvt_CdvdRead, (cdvd.BlockSize / 4) * 12); /* Data should be already buffered so simulate DMA time */
			}
			return;

		default:
			break;
	}
	HW_DMA3_CHCR &= ~0x01000000;
	psxDmaInterrupt(3);
}

void cdrReset(void)
{
	memset(&cdr, 0, sizeof(cdr));
	cdr.CurTrack = 1;
	cdr.File = 1;
	cdr.Channel = 1;
	cdReadTime = (PSXCLK / 1757) * BIAS;
}

bool cdrFreeze(SaveStateBase *s)
{
	u8 *saved_transfer = NULL;

	if (!(SaveState_FreezeTag(s, "cdrom")))
		return false;

	/* cdr is frozen whole, and it carries a host pointer: pTransfer walks
	 * cdr.Transfer as the drive hands bytes over. Writing the struct out
	 * verbatim put that address into the file, and reading it back in took
	 * the address from the file -- after which cdrRead2 does
	 * *cdr.pTransfer++ and psxDma3 copies up to 256KB from it into IOP RAM.
	 * The address was never meaningful outside the process that wrote it,
	 * so even an honest state was restoring a stale pointer.
	 *
	 * The pointer is always an offset into Transfer, so carry it as one.
	 * That keeps the block the same size, and a state written before this
	 * lands somewhere far outside Transfer and is clamped to the start
	 * rather than believed. */
	if (SaveState_IsSaving(s))
	{
		saved_transfer = cdr.pTransfer;
		cdr.pTransfer  = (u8 *)(uintptr_t)(saved_transfer
			? (size_t)(saved_transfer - cdr.Transfer) : 0);
	}

	SaveState_Freeze(s, cdr);

	if (SaveState_IsSaving(s))
		cdr.pTransfer = saved_transfer;
	else
	{
		size_t off = (size_t)(uintptr_t)cdr.pTransfer;

		if (off > sizeof(cdr.Transfer))
			off = 0;
		cdr.pTransfer = cdr.Transfer + off;

		/* What is left of the sector follows from where pTransfer is:
		 * a state from before the count has none, and one that puts
		 * the pointer outside the sector's data has nothing to read. */
		{
			const size_t start  = cdr_transfer_start(cdr.Mode);
			const size_t length = cdr_transfer_length(cdr.Mode);

			if (cdr.Readed == 1 && off >= start && off <= start + length)
				cdr.TransferRemaining = (u32)(start + length - off);
			else
			{
				cdr.pTransfer         = cdr.Transfer;
				cdr.TransferRemaining = 0;
				if (cdr.Readed == 1)
					cdr.Readed = 0;
			}
		}

		/* A read in flight has asked the disc for its next sector, and
		 * takes it when the read's time is up. The disc's buffer is not
		 * in the state - in the machine the state is loaded into it
		 * holds another sector, or none - so the sector is asked for
		 * again, as the PS2 drive's is (cdvdFreeze). Without this the
		 * read took whatever was there, or failed and was tried again a
		 * sector's time later. (A state from before the request was kept: the sector
		 * the drive is set to, which is the one asked for in all but a
		 * seek given during a read.) */
		if (cdr.Reading && cdr.RErr == 0)
			cdr.RErr = DoCDVDreadTrack(cdr.TrackRequested ? cdr.TrackRequested - 1u : (u32)msf_to_lsn(cdr.SetSector),
				CDVD_MODE_2340);
	}

	return SaveState_IsOkay(s);
}
