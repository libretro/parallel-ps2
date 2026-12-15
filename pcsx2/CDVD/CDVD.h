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

#pragma once

#include <retro_inline.h>
#include "CDVDcommon.h"
#include "CDVDnvram.h"

#ifdef __cplusplus
extern "C" {
#endif

#define btoi(b) ((b) / 16 * 10 + (b) % 16) /* BCD to u_char */
#define itob(i) ((i) / 10 * 16 + (i) % 10) /* u_char to BCD */

static INLINE s32 msf_to_lsn(const u8* Time)
{
	u32 lsn = Time[2];
	lsn += (Time[1] - 2) * 75;
	lsn += Time[0] * 75 * 60;
	return lsn;
}

static INLINE void lsn_to_msf(u8* Time, s32 lsn)
{
	u8 m, s, f;

	lsn += 150;
	m = lsn / 4500;       /* minuten */
	lsn = lsn - m * 4500; /* minuten rest */
	s = lsn / 75;         /* sekunden */
	f = lsn - (s * 75);   /* sekunden rest */
	Time[0] = itob(m);
	Time[1] = itob(s);
	Time[2] = itob(f);
}

static INLINE void lba_to_msf(s32 lba, u8* m, u8* s, u8* f)
{
	lba += 150;
	*m = lba / (60 * 75);
	*s = (lba / 75) % 60;
	*f = lba % 75;
}

typedef struct cdvdRTC
{
	u8 status;
	u8 second;
	u8 minute;
	u8 hour;
	u8 pad;
	u8 day;
	u8 month;
	u8 year;
} cdvdRTC;

typedef enum TrayStates
{
	CDVD_DISC_ENGAGED = 0,
	CDVD_DISC_DETECTING,
	CDVD_DISC_SEEKING,
	CDVD_DISC_EJECT,
	CDVD_DISC_OPEN
} TrayStates;

typedef struct cdvdTrayTimer
{
	u32 cdvdActionSeconds;
	TrayStates trayState;
} cdvdTrayTimer;

typedef struct cdvdStruct
{
	u8 nCommand;
	u8 Ready;
	u8 Error;
	u8 IntrStat;
	u8 Status;
	u8 StatusSticky;
	u8 DiscType;
	u8 sCommand;
	u8 sDataIn;
	u8 sDataOut;
	u8 HowTo;

	u8 NCMDParamBuff[16];
	u8 SCMDParamBuff[16];
	u8 SCMDResultBuff[16];

	u8 NCMDParamCnt;
	u8 NCMDParamPos;
	u8 SCMDParamCnt;
	u8 SCMDParamPos;
	u8 SCMDResultCnt;
	u8 SCMDResultPos;

	u8 CBlockIndex;
	u8 COffset;
	u8 CReadWrite;
	u8 CNumBlocks;

	/* Calculates the number of Vsyncs and once it reaches a total number of Vsyncs worth a second with respect to */
	/* the videomode's vertical frequency, it updates the real time clock. */
	int RTCcount;
	cdvdRTC RTC;

	u32 CurrentSector;
	int SectorCnt;
	int SeekCompleted;  /* change to bool. --arcum42 */
	int Reading; /* same here. */
	int WaitingDMA;
	int ReadMode;
	int BlockSize; /* Total bytes transfered at 1x speed */
	int Speed;
	int RetryCntMax;
	int CurrentRetryCnt;
	int ReadErr;
	int SpindlCtrl;

	u8 Key[16];
	u8 KeyXor;
	u8 decSet;

	u8 mg_buffer[65536];
	int mg_size;
	int mg_maxsize;
	int mg_datatype; /* 0-data(encrypted); 1-header */
	u8 mg_kbit[16];  /* last BIT key 'seen' */
	u8 mg_kcon[16];  /* last content key 'seen' */

	u8 TrayTimeout;
	u8 Action;        /* the currently scheduled emulated action */
	u32 SeekToSector; /* Holds the destination sector during seek operations. */
	u32 MaxSector;    /* Current disc max sector. */
	u32 ReadTime;     /* Avg. time to read one block of data (in Iop cycles) */
	u32 RotSpeed;     /* Rotational Speed */
	bool Spinning;    /* indicates if the Cdvd is spinning or needs a spinup delay */
	cdvdTrayTimer Tray;
	u8 nextSectorsBuffered;
	bool AbortRequested;
} cdvdStruct;

extern cdvdStruct cdvd;

extern void cdvdReadLanguageParams(u8* config);

/* Patch Manager's restart-only SLUS-20001 expansion cache. */
void cdvdSetTTTTheater(u32 crc);
void cdvdSetTTTCache(bool enabled, u32 crc);
bool cdvdTTTCacheEnabled(void);
/* Restore host eligibility after loading validated TTTXRAM RAM; no cache writes. */
bool cdvdRestoreTTTCache(u32 crc);
extern void cdvdReset(void);
extern void cdvdVsync(void);
extern void cdvdActionInterrupt(void);
extern void cdvdSectorReady(void);
extern void cdvdReadInterrupt(void);

/* We really should not have a function with the exact same name as a callback except for case! */
extern void cdvdNewDiskCB(void);
extern u8 cdvdRead(u8 key);
extern void cdvdWrite(u8 key, u8 rt);

extern s32 cdvdCtrlTrayOpen(void);
extern s32 cdvdCtrlTrayClose(void);
/* The settings the drive reads, from EmuConfig whenever it is rebuilt. */
extern void cdvdApplySettings(bool fast_cdvd);
/* The disc's boot ELF from SYSTEM.CNF into name (size bytes): 2 a PS2
 * disc (BOOT2), 1 a PS1 disc (BOOT), 0 none. */
extern int GetPS2ElfName(char* name, size_t size);
/* Boot-time query with the same type codes, without publishing region,
 * serial or ELF globals or emitting detection logs. region: -1/0/1.
 * A truncated path is rejected; outputs are empty/unknown on failure. */
int cdvdProbeBootElf(char* name, size_t size, int* region);
/* Re-reads the disc's serial and ELF CRC; elfoverride, when not NULL or
 * empty, names the ELF to take the CRC of instead. */
extern void cdvdReloadElfInfo(const char* elfoverride);
/* -1 unknown, 0 NTSC, 1 PAL; from SYSTEM.CNF VMODE of the last parsed disc. */
int cdvdGetDiscRegion(void);

extern char DiscSerial[];

#ifdef __cplusplus
}
#endif
