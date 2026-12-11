/* tlbexc: TLB exceptions from EE loads and stores, the same under the
 * interpreter and the recompilers.
 *
 * A synthetic BIOS sets up TLB entries and then makes loads and stores of
 * every width and kind (aligned, unaligned, FPU, 128-bit, in a branch delay
 * slot, at a constant address, through a base the recompiler cannot fold)
 * miss the TLB: no entry (refill), an entry with V clear (invalid), a store
 * to an entry with D clear (modified), an entry of another ASID. Every
 * exception goes to one handler that logs Cause, EPC and BadVAddr and does
 * what Linux does -- make the page pair valid, writable and mapped, and
 * return to execute the access again -- except for one pair, whose faults
 * it skips (EPC + 4), so that a load's destination register is seen to keep
 * its old value. The body keeps many registers dirty around every access,
 * in GPRs, MMI 128-bit registers and FPRs, so a recompiler that loses guest
 * state on the way out of a block shows in the register dump at the end.
 * TLBP is probed too.
 *
 * Most test pages sit at 0x40000000 + their physical address; the last
 * one is in low kuseg, which the core once mapped onto physical memory
 * outside the TLB. Only the TLB maps kuseg now, as on hardware.
 *
 * Usage: tlbexc <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled>
 *        prints the results; build.sh compares the runs and the log with
 *        the expected one. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#include <libretro.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define TX_HANDLE HMODULE
#define tx_dlopen(p) LoadLibraryA(p)
#define tx_mkdir(p) _mkdir(p)
#else
#include <dlfcn.h>
#define TX_HANDLE void*
#define tx_dlopen(p) dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define tx_mkdir(p) mkdir((p), 0755)
#endif

/* ---- a small MIPS assembler ---- */

static unsigned char s_rom[4 * 1024 * 1024];
static unsigned s_pc; /* ROM offset being written */

#define MAX_LABELS 64
#define MAX_FIXUPS 64
static struct { const char* name; unsigned addr; } s_labels[MAX_LABELS];
static int s_nlabels;
static struct { unsigned off; int jump; const char* name; } s_fixups[MAX_FIXUPS];
static int s_nfixups;

enum
{
	zero, at, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7,
	s0, s1, s2, s3, s4, s5, s6, s7, t8, t9, k0, k1, gp, sp, fp, ra
};

#define ROM_BASE 0xBFC00000u
#define C0_INDEX 0
#define C0_LO0 2
#define C0_LO1 3
#define C0_PAGEMASK 5
#define C0_BADV 8
#define C0_HI 10
#define C0_STATUS 12
#define C0_CAUSE 13
#define C0_EPC 14

static void at_rom(unsigned addr) { s_pc = addr - ROM_BASE; }
static void w(unsigned x)
{
	s_rom[s_pc] = (unsigned char)x; s_rom[s_pc + 1] = (unsigned char)(x >> 8);
	s_rom[s_pc + 2] = (unsigned char)(x >> 16); s_rom[s_pc + 3] = (unsigned char)(x >> 24);
	s_pc += 4;
}
static void label(const char* n) { s_labels[s_nlabels].name = n; s_labels[s_nlabels++].addr = ROM_BASE + s_pc; }
static void fixup(int jump, const char* n) { s_fixups[s_nfixups].off = s_pc; s_fixups[s_nfixups].jump = jump; s_fixups[s_nfixups++].name = n; }

static unsigned I(unsigned op, unsigned rs, unsigned rt, unsigned imm) { return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF); }
static unsigned RR(unsigned fn, unsigned rs, unsigned rt, unsigned rd, unsigned sa) { return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn; }

static void lui(unsigned rt, unsigned imm) { w(I(0x0F, zero, rt, imm)); }
static void ori(unsigned rt, unsigned rs, unsigned imm) { w(I(0x0D, rs, rt, imm)); }
static void andi(unsigned rt, unsigned rs, unsigned imm) { w(I(0x0C, rs, rt, imm)); }
static void addiu(unsigned rt, unsigned rs, int imm) { w(I(0x09, rs, rt, (unsigned)imm)); }
static void daddiu(unsigned rt, unsigned rs, int imm) { w(I(0x19, rs, rt, (unsigned)imm)); }
static void li(unsigned rt, unsigned v) { lui(rt, v >> 16); ori(rt, rt, v & 0xFFFF); }
static void addu(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x21, rs, rt, rd, 0)); }
static void daddu(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x2D, rs, rt, rd, 0)); }
static void xor_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x26, rs, rt, rd, 0)); }
static void and_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x24, rs, rt, rd, 0)); }
static void or_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x25, rs, rt, rd, 0)); }
static void sll(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x00, zero, rt, rd, sa)); }
static void srl(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x02, zero, rt, rd, sa)); }
static void dsll32(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x3C, zero, rt, rd, sa)); }
static void mem(unsigned op, unsigned rt, int off, unsigned base) { w(I(op, base, rt, (unsigned)off)); }
static void paddw(unsigned rd, unsigned rs, unsigned rt) { w((0x1Cu << 26) | (rs << 21) | (rt << 16) | (rd << 11) | 0x08); }
static void adds(unsigned fd, unsigned fs, unsigned ft) { w((0x11u << 26) | (16u << 21) | (ft << 16) | (fs << 11) | (fd << 6)); }
static void mtc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (4u << 21) | (rt << 16) | (rd << 11)); }
static void mfc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (rt << 16) | (rd << 11)); }
static void nop(void) { w(0); }
static void branch(unsigned op, unsigned rs, unsigned rt, const char* t) { fixup(0, t); w(I(op, rs, rt, 0)); }
static void bgez(unsigned rs, const char* t) { fixup(0, t); w((0x01u << 26) | (rs << 21) | (1u << 16)); }
static void j(const char* t) { fixup(1, t); w(0x02u << 26); }

#define LB 0x20
#define LW 0x23
#define LD 0x37
#define LQ 0x1E
#define SW 0x2B
#define SD 0x3F
#define SQ 0x1F
#define LWL 0x22
#define LWR 0x26
#define SWL 0x2A
#define SWR 0x2E
#define LDL 0x1A
#define LDR 0x1B
#define SDL 0x2C
#define SDR 0x2D
#define LWC1 0x31
#define SWC1 0x39

static void resolve(void)
{
	int i, k;
	for (i = 0; i < s_nfixups; i++)
	{
		unsigned tgt = 0, here = ROM_BASE + s_fixups[i].off, x;
		for (k = 0; k < s_nlabels; k++)
			if (!strcmp(s_labels[k].name, s_fixups[i].name))
				tgt = s_labels[k].addr;
		x = s_rom[s_fixups[i].off] | (s_rom[s_fixups[i].off + 1] << 8) |
			(s_rom[s_fixups[i].off + 2] << 16) | ((unsigned)s_rom[s_fixups[i].off + 3] << 24);
		if (s_fixups[i].jump)
			x |= (tgt >> 2) & 0x03FFFFFF;
		else
			x |= ((tgt - (here + 4)) >> 2) & 0xFFFF;
		s_pc = s_fixups[i].off;
		w(x);
	}
}

/* ---- the BIOS ---- */

static void tlb(unsigned idx, unsigned hi, unsigned lo0, unsigned lo1)
{
	addiu(t0, zero, (int)idx); mtc0(t0, C0_INDEX);
	li(t0, hi); mtc0(t0, C0_HI);
	li(t0, lo0); mtc0(t0, C0_LO0);
	li(t0, lo1); mtc0(t0, C0_LO1);
	mtc0(zero, C0_PAGEMASK);
	w(0x42000002); /* tlbwi */
}

#define PFN(pa) (((pa) >> 12) << 6)
#define G 1u
#define V 2u
#define D 4u

static void churn(void)
{
	/* dirty several registers just before a faulting access */
	addiu(s0, s0, 1); daddu(s1, s1, s0); xor_(s2, s2, s1);
	addiu(s3, s3, -3); dsll32(s4, s4, 1); daddu(s4, s4, s3);
}

static void base_from_ram(unsigned reg, unsigned va)
{
	li(t8, 0xA0000000u | 0x000F0F00u); li(t7, va); mem(SW, t7, 0, t8); mem(LW, reg, 0, t8);
}

static void build_bios(void)
{
	static const unsigned data[][2] = {
		{0x00101010, 0x11112222}, {0x00300040, 0x33334444}, {0x00600010, 0x55556666},
		{0x00900000, 0x77778888}, {0x00500020, 0x9999AAAA}, {0x00A00008, 0xBBBBCCCC},
		{0x00B00000, 0x3F800000}, {0x00101F00, 0xFFFFFF80}, {0x00200100, 0x12345678}};
	static const unsigned probes[] = {0x40100000, 0x40101234, 0x40200000, 0x40401FFF, 0x40500000, 0x40500005, 0x40600000};
	static const unsigned regs[] = {s0, s1, s2, s3, s4, s5, s6, s7, a2, a3, gp, fp};
	unsigned i;

	memset(s_rom, 0, sizeof(s_rom));
	/* The IOP starts at the reset vector too: it spins (PRId 0x1F; the
	 * EE's is 0x2E20), so it runs none of this. */
	at_rom(ROM_BASE);
	mfc0(k0, 15); srl(k0, k0, 8);
	branch(0x04, k0, zero, "iop"); nop(); /* beq */
	j("body"); nop();
	label("iop"); branch(0x04, zero, zero, "iop"); nop();
	at_rom(ROM_BASE + 0x200); j("handler"); nop(); /* refill, BEV */
	at_rom(ROM_BASE + 0x380); j("handler"); nop(); /* general, BEV */

	/* The handler: log, then skip (the 0x40E00000 pair) or map and retry. */
	at_rom(ROM_BASE + 0x3000);
	label("handler");
	lui(k0, 0xA00F);
	mem(SD, v0, 0x00, k0); mem(SD, v1, 0x08, k0); mem(SD, a0, 0x10, k0); mem(SD, a1, 0x18, k0);
	mem(LW, v0, 0x100, k0); sll(v1, v0, 4); addu(v1, v1, k0);
	mfc0(a0, C0_CAUSE); mem(SW, a0, 0x200, v1);
	mfc0(a0, C0_EPC);   mem(SW, a0, 0x204, v1);
	mfc0(a0, C0_BADV);  mem(SW, a0, 0x208, v1);
	addiu(v0, v0, 1); mem(SW, v0, 0x100, k0);
	mfc0(a0, C0_BADV); lui(v0, 0xFFFF); ori(v0, v0, 0xE000); and_(a0, a0, v0);
	lui(v0, 0x40E0); branch(0x05, a0, v0, "fix"); nop();
	mfc0(v0, C0_EPC); addiu(v0, v0, 4); mtc0(v0, C0_EPC);
	j("ret"); nop();
	label("fix");
	mfc0(a0, C0_BADV); lui(v0, 0xFFFF); ori(v0, v0, 0xE000); and_(a0, a0, v0);
	mfc0(v1, C0_HI); andi(v1, v1, 0xFF); or_(v0, a0, v1); mtc0(v0, C0_HI);
	w(0x42000008); /* tlbp */
	mfc0(v1, C0_INDEX);
	bgez(v1, "have"); nop();
	addiu(v1, zero, 5); mtc0(v1, C0_INDEX);
	label("have");
	sll(v0, a0, 4); srl(v0, v0, 16); sll(v0, v0, 6); ori(v0, v0, 7); mtc0(v0, C0_LO0);
	addiu(v0, v0, 0x40); mtc0(v0, C0_LO1);
	mtc0(zero, C0_PAGEMASK); w(0x42000002); w(0x0000000F); /* tlbwi; sync */
	label("ret");
	mem(LD, v0, 0x00, k0); mem(LD, v1, 0x08, k0); mem(LD, a0, 0x10, k0); mem(LD, a1, 0x18, k0);
	w(0x42000018); nop(); /* eret */

	/* The body. */
	at_rom(ROM_BASE + 0x4000);
	label("body");
	li(t0, 0x20400000); mtc0(t0, C0_STATUS); w(0x0000000F); /* CU1 | BEV, kernel */
	mtc0(zero, C0_HI);
	for (i = 0; i < 48; i++)
		tlb(i, 0x7F000000u + i * 0x2000u, 0, 0);
	tlb(0, 0x40100000, PFN(0x00100000) | V | D | G, PFN(0x00101000) | G);         /* odd page invalid */
	tlb(1, 0x40200000, PFN(0x00200000) | V | G,     PFN(0x00201000) | V | D | G); /* even page read-only */
	tlb(2, 0x40400000, PFN(0x00400000) | V | D | G, PFN(0x00401000) | V | D | G);
	tlb(3, 0x40500005, PFN(0x00500000) | V | D,     PFN(0x00501000) | V | D);     /* ASID 5 only */
	mtc0(zero, C0_HI);

	lui(k1, 0xA00F);
	for (i = 0; i < sizeof(probes) / sizeof(probes[0]); i++)
	{
		li(t0, probes[i]); mtc0(t0, C0_HI); w(0x42000008); mfc0(t1, C0_INDEX); mem(SW, t1, (int)(0xE00 + 4 * i), k1);
	}
	mtc0(zero, C0_HI);

	for (i = 0; i < sizeof(data) / sizeof(data[0]); i++)
	{
		li(t8, 0xA0000000u | data[i][0]); li(t7, data[i][1]); mem(SW, t7, 0, t8);
	}
	li(t8, 0x40400000);
	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
	{
		li(t7, (0x10101010u * (i + 1)) ^ 0x0F0Fu); mem(SW, t7, (int)(4 * i), t8);
	}
	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
		mem(LW, regs[i], (int)(4 * i), t8);

	churn(); li(t1, 0x40101010); mem(LW, t0, 0, t1); addu(s5, s5, t0);      /* invalid */
	churn(); li(t1, 0x40200020); mem(SW, s1, 0, t1); addu(s6, s6, s1);      /* modified */
	churn(); li(t1, 0x40300040); mem(LW, t2, 0, t1); addu(s7, s7, t2);      /* refill */
	churn(); li(t1, 0x40600010);                                            /* delay slot load */
	branch(0x04, zero, zero, "after4"); mem(LW, t3, 0, t1);
	nop();
	label("after4"); addu(a2, a2, t3);
	churn(); lui(t4, 0x4090); mem(LW, t5, 0, t4); addu(a3, a3, t5);         /* constant address */
	churn(); li(t1, 0x40500020); mem(LW, t6, 0, t1); addu(gp, gp, t6);      /* other ASID */
	churn(); li(t1, 0x40700000); mem(SD, s4, 8, t1); mem(SQ, s2, 16, t1);
	churn(); li(t1, 0x40800000); mem(LQ, t7, 0x40, t1);
	churn(); li(t1, 0x40101F00); mem(LB, v0, 0, t1); daddu(fp, fp, v0);
	churn(); li(t1, 0x40A00000);                                            /* delay slot store */
	branch(0x05, zero, s0, "after9"); mem(SW, s3, 0x10, t1);
	nop();
	label("after9"); mem(LW, a1, 0x10, t1); mem(LW, a0, 8, t1);
	churn(); li(t1, 0x40B00000); mem(LWC1, 1, 0, t1); adds(2, 1, 1);
	li(t1, 0x40C00000); mem(SWC1, 2, 0x20, t1); mem(LWC1, 3, 0x20, t1);
	churn(); li(t1, 0x40D00000); mem(SW, t1, 0, t1); addiu(t1, t1, 4);
	churn(); li(t1, 0x40200100); mem(LW, v1, 0, t1);

	/* skipped: the destination keeps the value it had */
	li(t1, 0x40E00000);
	churn(); addiu(s0, s0, 5); mem(LW, s0, 0, t1); daddu(s1, s1, s0);
	churn(); paddw(s2, s2, s3); mem(LQ, s2, 0x10, t1); paddw(s6, s6, s2);
	churn(); adds(4, 1, 1); mem(LWC1, 4, 0x20, t1); adds(5, 4, 1);
	churn(); or_(t8, t1, zero); mem(LD, t8, 0x30, t8); daddiu(t8, t8, 7);
	churn(); mem(SW, s5, 0x40, t1); mem(LB, a1, 0x41, t1);

	/* unaligned, constant bases */
	li(t1, 0x40F00000); churn(); mem(LWL, a2, 0x13, t1); mem(LWR, a2, 0x10, t1);
	li(t1, 0x41000000); churn(); mem(SWL, s4, 0x23, t1); mem(SWR, s4, 0x20, t1); mem(LW, a3, 0x20, t1);
	li(t1, 0x41100000); churn(); mem(LDL, gp, 0x37, t1); mem(LDR, gp, 0x30, t1);
	li(t1, 0x41200000); churn(); mem(SDL, s1, 0x47, t1); mem(SDR, s1, 0x40, t1); mem(LD, fp, 0x40, t1);
	li(t1, 0x40E00000);
	churn(); addiu(s5, s5, 9); mem(LWL, s5, 0x53, t1); daddu(s6, s6, s5);
	churn(); mem(SWR, s7, 0x60, t1);

	/* unaligned, bases the recompiler cannot fold: a miss on a store's read is a store miss */
	base_from_ram(t1, 0x41300000);
	churn(); mem(SWL, s4, 0x21, t1); mem(SWR, s3, 0x26, t1); mem(LW, a3, 0x24, t1);
	base_from_ram(t1, 0x41400000);
	churn(); mem(SDR, s1, 0x45, t1); mem(SDL, s2, 0x4A, t1); mem(LD, fp, 0x48, t1);
	base_from_ram(t1, 0x41500000);
	churn(); mem(LWR, a2, 0x11, t1); mem(LDL, gp, 0x1E, t1);
	base_from_ram(t1, 0x40E00000);
	churn(); addiu(s5, s5, 2); mem(LDR, s5, 0x73, t1); mem(SWL, s0, 0x82, t1); daddu(s6, s6, s5);

	/* low kuseg is the TLB's too: no entry covers 0x00340000, so this misses
	 * (refill) and the handler maps it like any other page */
	li(t8, 0xA0340040u); li(t7, 0x13572468u); mem(SW, t7, 0, t8);
	li(t1, 0x00340040); churn(); mem(LW, t9, 0, t1); daddu(s7, s7, t9);

	/* dump GPRs (128 bits) and FPRs through kseg1 */
	lui(k1, 0xA00E);
	for (i = 0; i < 32; i++)
		if (i != k1)
			mem(SQ, i, (int)(16 * i), k1);
	for (i = 0; i < 8; i++)
		mem(SWC1, i, (int)(0x200 + 4 * i), k1);
	lui(k1, 0xA00F); li(t0, 0x600DF00D); mem(SW, t0, 0xFF0, k1);
	label("spin"); branch(0x04, zero, zero, "spin"); nop();

	resolve();
	memcpy(s_rom + 0x1000, "RESET", 5);  s_rom[0x100C] = 0x00; s_rom[0x100D] = 0x10;
	memcpy(s_rom + 0x1010, "ROMDIR", 6); s_rom[0x101C] = 0x40;
	memcpy(s_rom + 0x1020, "ROMVER", 6); s_rom[0x102C] = 0x10;
	memcpy(s_rom + 0x1040, "0160AC20020207", 14);
}

/* ---- the frontend ---- */

static char s_dir[1024];
static const char* s_cpu;
static const char* s_fastmem;

static void tx_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_ERROR)
		return;
	va_start(ap, fmt);
	fprintf(stderr, "  [core] ");
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
static void tx_video(const void* d, unsigned wd, unsigned h, size_t p) { (void)d; (void)wd; (void)h; (void)p; }
static void tx_audio(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t tx_audio_batch(const int16_t* d, size_t f) { (void)d; return f; }
static void tx_poll(void) { }
static int16_t tx_input(unsigned p, unsigned d, unsigned i, unsigned id) { (void)p; (void)d; (void)i; (void)id; return 0; }

static bool tx_environment(unsigned cmd, void* data)
{
	struct retro_variable* var;
	switch (cmd)
	{
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
			((struct retro_log_callback*)data)->log = tx_log;
			return true;
		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
			*(const char**)data = s_dir;
			return true;
		case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
			*(unsigned*)data = 2;
			return true;
		case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
		case RETRO_ENVIRONMENT_SET_HW_RENDER:
			return true;
		case RETRO_ENVIRONMENT_GET_VARIABLE:
			var = (struct retro_variable*)data;
			var->value = NULL;
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_tlbexc.bin";
			else if (!strcmp(var->key, "pcsx2_renderer")) var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_fastboot")) var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))   var->value = s_cpu;
			else if (!strcmp(var->key, "pcsx2_fastmem"))  var->value = s_fastmem;
			return var->value != NULL;
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*(bool*)data = false;
			return true;
		default:
			return false;
	}
}

typedef void (*tx_fn_t)(void);
static tx_fn_t tx_sym(TX_HANDLE h, const char* name)
{
#ifdef _WIN32
	return (tx_fn_t)GetProcAddress(h, name);
#else
	void* obj = dlsym(h, name);
	tx_fn_t fn = 0;
	memcpy(&fn, &obj, sizeof(fn));
	return fn;
#endif
}

static unsigned rd32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

int main(int argc, char** argv)
{
	char path[1200];
	FILE* f;
	TX_HANDLE h;
	const unsigned char* ram;
	unsigned n, k;
	int frame;
	void (*set_environment)(retro_environment_t);
	void (*set_video)(retro_video_refresh_t);
	void (*set_audio)(retro_audio_sample_t);
	void (*set_audio_batch)(retro_audio_sample_batch_t);
	void (*set_poll)(retro_input_poll_t);
	void (*set_input)(retro_input_state_t);
	void (*init_fn)(void);
	void (*deinit_fn)(void);
	void (*run)(void);
	void (*unload_game)(void);
	bool (*load_game)(const struct retro_game_info*);
	void* (*get_memory_data)(unsigned);

	if (argc < 5 || strlen(argv[2]) + 48 > sizeof(s_dir))
	{
		fprintf(stderr, "usage: tlbexc <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled>\n");
		return 1;
	}
	s_cpu = argv[3];
	s_fastmem = argv[4];
	strcpy(s_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_dir);      tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_dir); tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_tlbexc.bin", s_dir);
	build_bios();
	f = fopen(path, "wb");
	if (!f || fwrite(s_rom, 1, sizeof(s_rom), f) != sizeof(s_rom) || fclose(f))
	{
		fprintf(stderr, "tlbexc: cannot write %s\n", path);
		return 1;
	}

	h = tx_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "tlbexc: cannot load %s\n", argv[1]);
		return 1;
	}
#define TX_GET(var, name) *(tx_fn_t*)&(var) = tx_sym(h, name)
	TX_GET(set_environment, "retro_set_environment");
	TX_GET(set_video, "retro_set_video_refresh");
	TX_GET(set_audio, "retro_set_audio_sample");
	TX_GET(set_audio_batch, "retro_set_audio_sample_batch");
	TX_GET(set_poll, "retro_set_input_poll");
	TX_GET(set_input, "retro_set_input_state");
	TX_GET(init_fn, "retro_init");
	TX_GET(deinit_fn, "retro_deinit");
	TX_GET(run, "retro_run");
	TX_GET(unload_game, "retro_unload_game");
	TX_GET(load_game, "retro_load_game");
	TX_GET(get_memory_data, "retro_get_memory_data");
	if (!set_environment || !set_video || !set_audio || !set_audio_batch || !set_poll || !set_input ||
		!init_fn || !deinit_fn || !run || !unload_game || !load_game || !get_memory_data)
	{
		fprintf(stderr, "tlbexc: core is missing a libretro export\n");
		return 2;
	}

	set_environment(tx_environment);
	set_video(tx_video);
	set_audio(tx_audio);
	set_audio_batch(tx_audio_batch);
	set_poll(tx_poll);
	set_input(tx_input);
	init_fn();
	if (!load_game(NULL))
	{
		fprintf(stderr, "tlbexc: retro_load_game failed\n");
		return 3;
	}
	/* The arm64 provider interprets the boot and runs its JIT only past a
	 * game's entry point: put the EE there, so the program runs on the JIT
	 * (the x86 one runs it either way). */
	{
		void (*game_started)(void);
		TX_GET(game_started, "ps2_audit_ee_game_started");
		if (!game_started)
		{
			fprintf(stderr, "tlbexc: core is missing ps2_audit_ee_game_started\n");
			return 2;
		}
		game_started();
	}
	for (frame = 0; frame < 10; frame++)
		run();

	ram = (const unsigned char*)get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	printf("done %08x\n", rd32(ram + 0xF0FF0));
	printf("tlbp");
	for (k = 0; k < 7; k++)
		printf(" %08x", rd32(ram + 0xF0E00 + 4 * k));
	printf("\n");
	n = rd32(ram + 0xF0100);
	printf("exceptions %u\n", n);
	for (k = 0; k < n && k < 64; k++)
		printf("exc %2u cause %08x epc %08x badv %08x\n", k,
			rd32(ram + 0xF0200 + 16 * k), rd32(ram + 0xF0204 + 16 * k), rd32(ram + 0xF0208 + 16 * k));
	for (k = 0; k < 32; k++)
		printf("gpr %2u %08x%08x%08x%08x\n", k, rd32(ram + 0xE0000 + 16 * k + 12), rd32(ram + 0xE0000 + 16 * k + 8),
			rd32(ram + 0xE0000 + 16 * k + 4), rd32(ram + 0xE0000 + 16 * k));
	for (k = 0; k < 8; k++)
		printf("fpr %u %08x\n", k, rd32(ram + 0xE0200 + 4 * k));
	{
		static const unsigned addrs[] = {0x200020, 0x700008, 0x70000c, 0x700010, 0x700014, 0x700018, 0x70001c,
			0xA00010, 0xC00020, 0xD00000, 0x1000020, 0x1200040, 0x1200044, 0x1300020, 0x1300024, 0x1400040,
			0x1400044, 0x1400048, 0x140004c, 0xE00040, 0xE00060, 0xE00080};
		for (k = 0; k < sizeof(addrs) / sizeof(addrs[0]); k++)
			printf("mem %08x %08x\n", addrs[k], rd32(ram + addrs[k]));
	}
	unload_game();
	deinit_fn();
	return 0;
}
