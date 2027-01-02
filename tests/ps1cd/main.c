/* The PS1 CD-ROM's data side (pcsx2/CDVD/Ps1CD.c, linked whole), for a
 * PS1 game run in PS1 mode:
 *
 *   - the data register hands over the part of the sector the mode asks
 *     for -- 2048, 2328 or 2340 bytes -- and zero after it, never what
 *     lies past the sector;
 *   - with nothing latched it reads zero (the transfer pointer is null
 *     after a reset, and was followed once a read had started);
 *   - a DMA takes what the sector has left, however many words the
 *     channel asks for, and writes nothing past the end of IOP memory;
 *   - a state that puts the transfer pointer outside the sector's data
 *     reads nothing, and one from before the count picks up where the
 *     pointer is;
 *   - a sector takes 1/75 s at single speed and 1/150 s at double,
 *     whatever speed the PS2 drive has the disc at.
 * C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "R3000A.h"
#include "IopHw.h"
#include "IopMem.h"
#include "IopDma.h"
#include "SaveState.h"
#include "CDVD/CDVD.h"
#include "CDVD/Ps1CD.h"

/* ---- what Ps1CD.c reaches ---- */
PCSX2_ALIGN(16) psxRegisters psxRegs;
PCSX2_ALIGN(__pagealignsize) u8 iopHw[PS2MEM_IOP_HARDWARE];
IopVM_MemoryAllocMess* iopMem;
u32 ps2_exposed_iop_ram = PS2MEM_IOP_RAM;
s64 PSXCLK = 33868800;
cdvdStruct cdvd;
CDVD_API* CDVD; /* no command here asks the disc anything */

static u32 cleared_addr, cleared_words;
static void cpu_clear(u32 addr, u32 size) { cleared_addr = addr; cleared_words = size; }
static R3000Acpu cpu = { NULL, NULL, NULL, cpu_clear, NULL };
R3000Acpu* psxCpu = &cpu;

static s32 read_cycles = -1;
void PSX_INT(IopEventId n, s32 ecycle)
{
	if (n == IopEvt_CdromRead)
		read_cycles = ecycle;
}
void iopIntcIrq(uint irq) { (void)irq; }
void psxDmaInterrupt(int n) { (void)n; }
static u32 asked_lsn = 0xffffffffu, asked_count;
s32 DoCDVDreadTrack(u32 lsn, int mode) { (void)mode; asked_lsn = lsn; asked_count++; return 0; }
static u8 sector[2352];
s32 DoCDVDgetBuffer(u8* buffer) { memcpy(buffer, sector, sizeof(sector)); return 0; }

/* the state, to and from one block */
static u8 state[sizeof(cdrStruct)];
bool SaveState_FreezeTag(SaveStateBase* s, const char* src) { (void)s; (void)src; return true; }
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size)
{
	if (size != (int)sizeof(state))
		return;
	if (s->is_saving)
		memcpy(state, data, sizeof(state));
	else
		memcpy(data, state, sizeof(state));
}

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

static void latch(int mode)
{
	int i;
	cdrReset();
	for (i = 0; i < (int)sizeof(cdr.Transfer); i++)
		cdr.Transfer[i] = (u8)(i * 7 + 1);
	cdr.Mode   = mode;
	cdr.Readed = 0;
	cdrWrite0(0);    /* index 0 */
	cdrWrite3(0x80); /* want data */
}

int main(void)
{
	static const int modes[4]   = { 0x00, 0x10, 0x20, 0x30 };
	static const int starts[4]  = { 12, 12, 0, 0 };
	static const int lengths[4] = { 2048, 2328, 2340, 2340 };
	const size_t ram = PS2MEM_IOP_RAM;
	int m, i;

	iopMem = (IopVM_MemoryAllocMess*)malloc(sizeof(*iopMem));
	if (!iopMem)
		return 1;

	printf("ps1cd\n");
	for (m = 0; m < 4; m++)
	{
		int ok = 1, zero = 1;
		char what[96];

		latch(modes[m]);
		for (i = 0; i < lengths[m]; i++)
			ok &= cdrRead2() == (u8)((starts[m] + i) * 7 + 1);
		/* well past the sector and the structure it sits in */
		memset(cdr.Prev, 0xEE, sizeof(cdr.Prev));
		memset(cdr.Param, 0xEE, sizeof(cdr.Param));
		for (i = 0; i < 100000; i++)
			zero &= cdrRead2() == 0;
		sprintf(what, "mode %02x: the data register hands over %d bytes from %d", modes[m], lengths[m], starts[m]);
		CHECK(ok, what);
		sprintf(what, "mode %02x: and zero after them", modes[m]);
		CHECK(zero, what);

		/* the same sector by DMA, the channel asking for all it can */
		latch(modes[m]);
		memset(iopMem, 0xCC, sizeof(*iopMem));
		psxDma3(0x1000, 0xffff, 0x11000000);
		ok = 1;
		for (i = 0; i < lengths[m]; i++)
			ok &= iopMem->Main[0x1000 + i] == (u8)((starts[m] + i) * 7 + 1);
		for (i = lengths[m]; i < 0x60000; i++)
			ok &= iopMem->Main[0x1000 + i] == 0xCC;
		sprintf(what, "mode %02x: a DMA of 0xffff words takes the sector's %d bytes and no more", modes[m], lengths[m]);
		CHECK(ok && cleared_words == (u32)lengths[m] / 4, what);
		/* and a second one has nothing left to take */
		memset(iopMem, 0xCC, sizeof(*iopMem));
		psxDma3(0x1000, 0xffff, 0x11000000);
		ok = 1;
		for (i = 0; i < 0x4000; i++)
			ok &= iopMem->Main[0x1000 + i] == 0xCC;
		sprintf(what, "mode %02x: a second DMA takes nothing", modes[m]);
		CHECK(ok, what);
	}

	/* the end of IOP memory */
	latch(0x20);
	memset(iopMem, 0xCC, sizeof(*iopMem));
	psxDma3((u32)ram - 16, 0xffff, 0x11000000);
	{
		int ok = 1;
		for (i = 0; i < 16; i++)
			ok &= iopMem->Main[ram - 16 + i] == (u8)(i * 7 + 1);
		for (i = 0; i < (int)sizeof(iopMem->P); i++)
			ok &= iopMem->P[i] == 0xCC;
		CHECK(ok, "a DMA at the end of IOP memory stops there");
	}

	/* nothing latched: after a reset, and once a read has started */
	cdrReset();
	CHECK(cdrRead2() == 0, "after a reset the data register reads zero");
	cdr.Readed = 0xff; /* as a read command leaves it until a sector is in */
	CHECK(cdrRead2() == 0 && cdrRead2() == 0, "with a read started and no sector latched it reads zero");

	/* states */
	{
		SaveStateBase s;
		cdrStruct* img = (cdrStruct*)state;

		memset(&s, 0, sizeof(s));
		latch(0x00);
		for (i = 0; i < 100; i++)
			cdrRead2();
		s.is_saving = true;
		cdrFreeze(&s);
		s.is_saving = false;

		cdrReset();
		cdrFreeze(&s);
		CHECK(cdr.TransferRemaining == 2048 - 100 && cdrRead2() == (u8)((12 + 100) * 7 + 1),
			"a state taken mid-sector reads on from where it was");

		/* one from before the count: none in it */
		img->TransferRemaining = 0;
		cdrReset();
		cdrFreeze(&s);
		CHECK(cdr.TransferRemaining == 2048 - 100, "a state without the count has it worked out from the pointer");

		/* the pointer past the sector's data, and far outside the buffer */
		img->pTransfer = (u8*)(size_t)2350;
		cdrReset();
		cdrFreeze(&s);
		CHECK(cdr.TransferRemaining == 0 && cdrRead2() == 0, "a state with the pointer past the data reads nothing");
		img->pTransfer = (u8*)(size_t)0x7fff0000u;
		img->TransferRemaining = 0x10000000u;
		cdrReset();
		cdrFreeze(&s);
		memset(iopMem, 0xCC, sizeof(*iopMem));
		psxDma3(0x1000, 0xffff, 0x11000000);
		CHECK(cdr.TransferRemaining == 0 && iopMem->Main[0x1000] == 0xCC,
			"a state with the pointer outside the buffer and a count of its own reads nothing");

		/* a read in flight: the sector it asked the disc for is asked for
		 * again by a load (the disc's buffer is not the state's), the one
		 * the drive is set to for a state from before the request was
		 * kept, and none with no read going */
		cdrReset();
		cdr.Reading = 1;
		cdr.RErr = 0;
		cdr.SetSector[0] = 0; cdr.SetSector[1] = 2; cdr.SetSector[2] = 16; /* lsn 16 */
		cdr.TrackRequested = 4242u + 1u;
		s.is_saving = true;
		cdrFreeze(&s);
		s.is_saving = false;
		cdrReset();
		asked_count = 0;
		cdrFreeze(&s);
		CHECK(asked_count == 1 && asked_lsn == 4242u, "a load does not ask the disc for the read's sector again");
		img->TrackRequested = 0;
		cdrReset();
		asked_count = 0;
		cdrFreeze(&s);
		CHECK(asked_count == 1 && asked_lsn == 16u, "a state without the request does not ask for the drive's sector");
		img->Reading = 0;
		cdrReset();
		asked_count = 0;
		cdrFreeze(&s);
		CHECK(asked_count == 0, "a load with no read going asks the disc for a sector");
	}

	/* a sector's time */
	for (m = 0; m < 2; m++)
	{
		const s32 want = (s32)(33868800 / 75) >> m;
		cdrReset();
		cdvd.Speed = 24; /* the PS2 drive's, for a CD */
		setPs1CDVDSpeed();
		cdr.Mode    = m ? 0x80 : 0;
		cdr.Reading = 1;
		cdr.Stat    = 0;
		read_cycles = -1;
		cdrReadInterrupt();
		if (read_cycles != want)
			printf("  (next sector in %d cycles, %d expected)\n", (int)read_cycles, (int)want);
		CHECK(read_cycles == want, m ? "double speed: a sector every 1/150 s" : "single speed: a sector every 1/75 s");
	}

	/* after a load: the clock and the sector's time are the PS1's when the
	 * loaded IOP registers say PS1 mode, whatever the machine had, and the
	 * PS2's when they do not */
	PSXCLK = 36864000;
	cdrReset();
	psxHu32(HW_ICFG) = 0x8;
	cdrStateLoaded();
	cdr.Reading = 1;
	read_cycles = -1;
	cdrReadInterrupt();
	CHECK(PSXCLK == 33868800 && read_cycles == (s32)(33868800 / 75), "a PS1 mode state loaded into a PS2 mode machine keeps the PS2's clock");
	psxHu32(HW_ICFG) = 0;
	cdrStateLoaded();
	CHECK(PSXCLK == 36864000, "a PS2 mode state loaded into a PS1 mode machine keeps the PS1's clock");

	free(iopMem);
	if (fails)
	{
		printf("ps1cd: %d FAILED\n", fails);
		return 1;
	}
	printf("ps1cd: ok\n");
	return 0;
}
