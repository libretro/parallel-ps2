/*  CDVD seek and read timing.
 *
 *  A DVD-Video disc times as a DVD.
 *
 *  The callers already pick the DVD rotation and sector rates for it via
 *  cdvdIsDVD(), but the CLV/CAV position curve used the CD's 360000-sector
 *  surface, so past ~700 MB every DVD-Video sector timed as the outer edge
 *  and dual-layer discs lost their layer-1 offset. A DVD-Video disc must
 *  time exactly as a PS2 DVD does at the same sector.
 *
 *
 *  CAV turns at the minimum rotation times the speed, so the outer edge
 *  reads at that speed exactly; it took the maximum, the inner edge's
 *  (PCSX2/pcsx2 68cca12).
 *
 *  A seek to a sector behind the current one cancels the read ahead:
 *  nothing buffered ahead serves it. It used to keep the read ahead,
 *  less the distance, as for a seek forward (68cca12).
 *
 *  Changing from CAV to CLV costs a ramp of a full spin up (a third of a
 *  second) over the fastest CAV speed's RPM, per RPM changed
 *  (PCSX2/pcsx2 1e4f91a).
 *
 *  Includes CDVD.c to reach its static timing functions; the build drops
 *  every section the test does not reach, so only the CDVD API pointer
 *  and what cdvdStartSeek reaches of the IOP need stubs.
 */

#include "../../pcsx2/CDVD/CDVD.c"

static u32 s_layer1;
static s32 s_dual;
static bool physical;
bool CDVDsys_IsPhysical(void) { return physical; }
CDVD_SourceType CDVDsys_GetSourceType(void) { return CDVD_SOURCE_NODISC; }
u32 ElfCRC;
bool isofs_file_open(isofs_file_t* f, const isofs_dir_t* d, const char* path)
{
	(void)f; (void)d; (void)path;
	return false;
}
static s32 event_cycles;

static s32 CALLBACK stub_getDualInfo(s32* dualType, u32* layer1Start)
{
	*dualType    = s_dual;
	*layer1Start = s_layer1;
	return 1;
}

static CDVD_API s_api;
CDVD_API* CDVD = &s_api;

/* What cdvdStartSeek reaches of the IOP: no events are run. */
psxRegisters psxRegs;
EEVM_MemoryAllocMess* eeMem;
void PSX_INT(IopEventId n, s32 ecycle) { psxRegs.interrupt |= 1u << n; event_cycles = ecycle; }
int psxRemainingCycles(IopEventId n) { (void)n; return 0; }

/* No sector should be fetched during either lead-out event. */
static int failures;
PCSX2_ALIGN(__pagealignsize) u8 iopHw[PS2MEM_IOP_HARDWARE];
IopVM_MemoryAllocMess* iopMem;
u32 ps2_exposed_iop_ram;
cdrStruct cdr;
R3000Acpu* psxCpu;
retro_log_printf_t log_cb;
void psxDmaInterrupt(int n) { (void)n; failures++; }
void iopIntcIrq(uint irqType) { (void)irqType; }
void psxSetNextBranchDelta(s32 delta) { (void)delta; }
s32 DoCDVDreadTrack(u32 lsn, int mode) { (void)lsn; (void)mode; failures++; return -1; }
s32 DoCDVDgetBuffer(u8* buffer) { (void)buffer; failures++; return -1; }

static void same_as_ps2dvd(const char* name, u8 spindle, u32 sector)
{
	u32 rot_v, rot_p, read_v, read_p;

	cdvd.SpindlCtrl   = spindle;
	cdvd.SeekToSector = sector;
	cdvd.Speed        = 4;

	cdvd.DiscType = CDVD_TYPE_DVDV;
	rot_v  = cdvdRotationTime(MODE_DVDROM);
	read_v = cdvdBlockReadTime(MODE_DVDROM);

	cdvd.DiscType = CDVD_TYPE_PS2DVD;
	rot_p  = cdvdRotationTime(MODE_DVDROM);
	read_p = cdvdBlockReadTime(MODE_DVDROM);

	if (rot_v != rot_p || read_v != read_p)
	{
		printf("  FAIL %-30s DVD-Video rot %u read %u, PS2 DVD rot %u read %u\n",
			name, (unsigned)rot_v, (unsigned)read_v, (unsigned)rot_p, (unsigned)read_p);
		failures++;
	}
}

static void check(int ok, const char* what)
{
	if (!ok)
	{
		printf("  FAIL %s\n", what);
		failures++;
	}
}

/* The last DMA increments CurrentSector and clears Reading before the
 * delayed completion event. BloodRayne 2 reads to the end of the DVD
 * while building the menu archive index. */
static void read_at_leadout(void)
{
	int remaining;
	for (remaining = 0; remaining <= 1; remaining++)
	{
		memset(&cdvd, 0, sizeof(cdvd));
		cdvd.SeekCompleted = true;
		cdvd.CurrentSector = cdvd.MaxSector = 1000;
		cdvd.SectorCnt = remaining;
		cdvd.Reading = remaining != 0;
		cdvdReadInterrupt();
		check(cdvd.IntrStat & (1 << Irq_CommandComplete), "lead-out command completes");
		check(cdvd.Error == (remaining ? 0x32 : 0), "only an outstanding sector past lead-out fails");
	}
}

static void cav_rotation(void)
{
	cdvd.SpindlCtrl = CDVD_SPINDLE_CAV;
	cdvd.Speed      = 4;
	cdvd.DiscType   = CDVD_TYPE_PS2DVD;
	check(cdvdRotationTime(MODE_DVDROM) == (u32)((u64)PSXCLK * 60 / (DVD_MIN_ROTATION_X1 * 4)),
		"CAV DVD 4x turns at the minimum rotation times four");
	cdvd.Speed    = 24;
	cdvd.DiscType = CDVD_TYPE_PS2CD;
	check(cdvdRotationTime(MODE_CDROM) == (u32)((u64)PSXCLK * 60 / (CD_MIN_ROTATION_X1 * 24)),
		"CAV CD 24x turns at the minimum rotation times 24");
}

/* A spinning DVD, reading at sector 1000 with eight sectors buffered */
static void reading_at_1000(void)
{
	memset(&cdvd, 0, sizeof(cdvd));
	cdvd.DiscType      = CDVD_TYPE_PS2DVD;
	cdvd.Spinning      = true;
	cdvd.Action        = cdvdAction_Read;
	cdvd.Speed         = 4;
	cdvd.BlockSize     = 2064;
	cdvd.CurrentSector = 1000;
	cdvd.nextSectorsBuffered = 8;
	cdvd.RotSpeed      = cdvdRotationTime(MODE_DVDROM);
}

static void read_ahead(void)
{
	reading_at_1000();
	cdvdStartSeek(1002, MODE_DVDROM, false, true);
	check(cdvd.nextSectorsBuffered == 6, "a seek 2 sectors forward keeps the rest of the read ahead");

	reading_at_1000();
	cdvdStartSeek(998, MODE_DVDROM, false, true);
	check(cdvd.nextSectorsBuffered == 0, "a seek 2 sectors back cancels the read ahead");
}

static void clv_ramp(void)
{
	u32 cav_rot, clv_rot, got;
	u64 d_rpm, want;

	reading_at_1000();
	cdvd.SpindlCtrl = CDVD_SPINDLE_CAV;
	cav_rot = cdvdRotationTime(MODE_DVDROM);
	cdvd.SpindlCtrl = 0;
	cdvd.SeekToSector = 1000000;
	clv_rot = cdvdRotationTime(MODE_DVDROM);

	reading_at_1000();
	cdvd.SpindlCtrl = 0;
	cdvd.RotSpeed   = cav_rot;
	/* a full seek: the seek, then the ramp, nothing else */
	got = cdvdStartSeek(1000000, MODE_DVDROM, true, true);
	d_rpm = (u64)PSXCLK * 60 / clv_rot - (u64)PSXCLK * 60 / cav_rot;
	if ((s64)d_rpm < 0)
		d_rpm = (u64)(-(s64)d_rpm);
	want = Cdvd_FullSeek_Cycles + (u64)PSXCLK * d_rpm / (3ULL * DVD_MIN_ROTATION_X1 * 4);
	if (got != (u32)want)
		printf("    full seek from CAV to CLV took %u cycles, want %u\n", (unsigned)got, (unsigned)want);
	check(got == (u32)want, "CAV to CLV costs a third of a second over the fastest CAV RPM, per RPM");
}

int main(void)
{
	int drive, fast, ready;
	s_api.getDualInfo = stub_getDualInfo;
	for (drive = 0; drive < 2; drive++)
		for (fast = 0; fast < 2; fast++)
			for (ready = 0; ready < 2; ready++)
			{
				physical = drive != 0;
				cdvdApplySettings(fast != 0);
				psxRegs.interrupt = 0;
				if (ready)
					CDVDSECTORREADY_INT(10000);
				else
					CDVDREAD_INT(10000);
				check(event_cycles == (fast && !drive ? 500 : 10000),
					"physical media ignores Fast CDVD for read and sector-ready events");
			}
	physical = false;
	cdvdApplySettings(false);

	s_dual   = 0;
	s_layer1 = 0xFFFFFFFFu;
	same_as_ps2dvd("CLV single layer, mid disc", 0, 1000000);
	same_as_ps2dvd("CAV single layer, mid disc", CDVD_SPINDLE_CAV, 1000000);

	s_dual   = 1;
	s_layer1 = 2000000;
	same_as_ps2dvd("CLV dual layer, layer 1", 0, 2100000);
	same_as_ps2dvd("CAV dual layer, layer 1", CDVD_SPINDLE_CAV, 2100000);

	s_dual   = 0;
	s_layer1 = 0xFFFFFFFFu;
	cav_rotation();
	read_ahead();
	clv_ramp();
	read_at_leadout();

	if (failures)
	{
		printf("cdvdtime: %d failure(s)\n", failures);
		return 1;
	}
	printf("cdvdtime: all cases pass\n");
	return 0;
}
