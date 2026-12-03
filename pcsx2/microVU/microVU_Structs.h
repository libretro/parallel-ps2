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

#include "microVU_Types.h"

#include <string.h>
#include <stdlib.h>

typedef struct microBlockManager microBlockManager;

typedef struct microBlockLink
{
	microBlock block;
	struct microBlockLink* next;
} microBlockLink;

typedef struct microBlockLinkRef
{
	microBlock* pBlock;
	u64 quick;
} microBlockLinkRef;

#include "microVU_Arena.h"


#define mProgSize (0x4000 / 4)
struct microProgram
{
	u32                data [mProgSize];     /* Holds a copy of the VU microProgram */
	microBlockManager* block[mProgSize / 2]; /* Array of Block Managers */
	microRangeList     ranges;               /* The ranges of the microProgram that have already been recompiled */
	u32 startPC; /* Start PC of this program */
	int idx;     /* Program index */
};

typedef struct microProgramQuick
{
	microBlockManager* block; /* Quick reference to valid microBlockManager for current startPC */
	microProgram*      prog;  /* The microProgram who is the owner of 'block' */
} microProgramQuick;

typedef struct microProgManager
{
	microIR            IRinfo;             /* IR information */
	microProgramList   prog [mProgSize/2]; /* List of microPrograms indexed by startPC values */
	microProgramQuick  quick[mProgSize/2]; /* Quick reference to valid microPrograms for current execution */
	microProgram*      cur;                /* Pointer to currently running MicroProgram */
	int                total;              /* Total Number of valid MicroPrograms */
	int                isSame;             /* Current cached microProgram is Exact Same program as vuRegs[mVU->index].Micro (-1 = unknown, 0 = No, 1 = Yes) */
	int                cleared;            /* Micro Program is Indeterminate so must be searched for (and if no matches are found then recompile a new one) */
	u32                curFrame;           /* Frame Counter */
	u8*                codePtr;            /* Pointer to program's recompilation code */
	u8*                codeStart;          /* Start of program's rec-cache */
	u8*                codeEnd;            /* Limit of program's rec-cache */
	microRegInfo       lpState;            /* Pipeline state from where program left off (useful for continuing execution) */
} microProgManager;

#define mVUdispCacheSize ((uint)(__pagesize * 2)) /* Dispatcher Cache Size (in bytes; dispatchers + emitted helpers incl. the exact-multiply tree stub) */
#define mVUcacheSafeZone ((uint)(3)) /* Safe-Zone for program recompilation (in megabytes) */
#define mVUcacheReserve ((uint)(64)) /* mVU0, mVU1 Reserve Cache Size (in megabytes) */
