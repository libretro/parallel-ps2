/* eeunalignrec: the EE's unaligned load and store pairs (LDL/LDR, LWL/LWR,
 * SDL/SDR, SWL/SWR), which the recompilers fuse into one unaligned host
 * access, at every offset around a page boundary and in mid-page, held to
 * the bytes the EE reads and writes. Without fastmem the arm64 recompiler
 * takes a pair inline only when both of its ends are on one page: the
 * offsets that cross must come out the same.
 *
 * A synthetic BIOS copies a program and a two-page byte pattern into RAM.
 * The program loads each pair from the pattern and stores the result, and
 * quadwords from it with LQC2, stored back with SQC2; it
 * clears 32 bytes around each store's target, stores a known value with
 * the pair, and leaves the bytes for the harness to compare.
 *
 * Usage: eeunalignrec <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#include <libretro.h>

#include "common/Pcsx2Types.h"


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

#define MAX_LABELS 256
#define MAX_FIXUPS 256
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
static void addiu(unsigned rt, unsigned rs, int imm) { w(I(0x09, rs, rt, (unsigned)imm)); }
static void li(unsigned rt, unsigned v) { lui(rt, v >> 16); ori(rt, rt, v & 0xFFFF); }
static void srl(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x02, zero, rt, rd, sa)); }
static void mem(unsigned op, unsigned rt, int off, unsigned base) { w(I(op, base, rt, (unsigned)off)); }
static void mtc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (4u << 21) | (rt << 16) | (rd << 11)); }
static void mfc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (rt << 16) | (rd << 11)); }
static void nop(void) { w(0); }
static void branch(unsigned op, unsigned rs, unsigned rt, const char* t) { fixup(0, t); w(I(op, rs, rt, 0)); }
static void j(const char* t) { fixup(1, t); w(0x02u << 26); }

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

/* ---- the program ---- */

#define LD 0x37
#define SD 0x3F
#define LW 0x23
#define SW 0x2B
#define LDL 0x1A
#define LDR 0x1B
#define LWL 0x22
#define LWR 0x26
#define SDL 0x2C
#define SDR 0x2D
#define SWL 0x2A
#define SWR 0x2E
#define LQC2 0x36
#define SQC2 0x3E
#define OUTQ 0x80840000u /* LQC2 results, by SQC2 */
#define OUTQ_PHYS 0x00840000u
#define JR_RA 0x03E00008u

#define PROG_ROM 0x20000u
#define PROG 0x80200000u
#define PAT_OFF 0x40000u        /* the pattern, in the copied image */
#define PAT (PROG + PAT_OFF)    /* two pages, page-aligned */
#define OUT 0x80800000u         /* load results */
#define OUT_PHYS 0x00800000u
#define STO 0x80900000u         /* store targets: a page each */
#define STO_PHYS 0x00900000u
#define VAL0 0x8877665544332211ull

/* Through the TLB: a guest page pair whose host pages are not neighbours.
 * V_LOAD's first page holds a copy of the pattern's first page with a
 * page of filler after it in the host; its second page is the pattern's
 * second. A pair across the boundary must read both guest pages, not run
 * on into the filler. V_STORE does the same for stores. */
#define V_LOAD  0x20000000u
#define V_STORE 0x20010000u
#define PAT_PHYS (PAT - 0x80000000u)
#define STX0_PHYS 0x00A00000u    /* V_STORE's first page */
#define STX1_PHYS 0x00A05000u    /* and its second, not next to it */
#define OUTV 0x80880000u         /* the TLB runs' results */
#define OUTV_PHYS 0x00880000u
#define PFN(pa) (((pa) >> 12) << 6)
#define G 1u
#define V 2u
#define D 4u

static void tlb(unsigned idx, unsigned hi, unsigned lo0, unsigned lo1)
{
	addiu(t0, zero, (int)idx); mtc0(t0, C0_INDEX);
	li(t0, hi); mtc0(t0, C0_HI);
	li(t0, lo0); mtc0(t0, C0_LO0);
	li(t0, lo1); mtc0(t0, C0_LO1);
	mtc0(zero, C0_PAGEMASK);
	w(0x42000002); /* tlbwi */
}

static u8 pat_byte(u32 i) { return (u8)(i * 7u + 3u + (i >> 8)); }

/* The offsets tried: across the boundary between the two pages, and some
 * in the first page's middle */
static u32 s_offs[64];
static unsigned s_noffs;

static void plan(void)
{
	u32 o;
	s_noffs = 0;
	for (o = 0x1000 - 12; o <= 0x1000 + 4; o++)
		s_offs[s_noffs++] = o;
	for (o = 0x100; o < 0x108; o++)
		s_offs[s_noffs++] = o;
}

/* kinds: 0 LDL/LDR, 1 LWL/LWR, 2 SDL/SDR, 3 SWL/SWR */
static unsigned kind_size(unsigned k) { return (k == 0 || k == 2) ? 8 : 4; }

static void pair(unsigned kind, unsigned rt, unsigned base, int off)
{
	const unsigned size = kind_size(kind);
	static const unsigned left[4] = {LDL, LWL, SDL, SWL}, right[4] = {LDR, LWR, SDR, SWR};
	mem(left[kind], rt, off + (int)size - 1, base);
	mem(right[kind], rt, off, base);
}

static void build_bios(void)
{
	unsigned i, k, nwords;
	memset(s_rom, 0, sizeof(s_rom));
	plan();

	at_rom(ROM_BASE + PROG_ROM);
	/* loads: t1 from the pattern at PAT + offset, stored at s0 */
	for (k = 0; k < 2; k++)
		for (i = 0; i < s_noffs; i++)
		{
			li(t1, 0xDEADBEEFu);
			pair(k, t1, s1, (int)s_offs[i] - 0x1000);
			mem(SD, t1, 0, s0);
			addiu(s0, s0, 8);
		}
	/* stores: the page for test n at STO + n * 0x1000, its target at the
	 * offset's place in it; 32 bytes cleared around it first */
	for (k = 2; k < 4; k++)
		for (i = 0; i < s_noffs; i++)
		{
			const u32 n = (k - 2) * s_noffs + i;
			const u32 target = STO + n * 0x2000u + s_offs[i];
			const u32 lo = (target & ~7u) - 8;
			li(t2, lo);
			mem(SD, zero, 0, t2); mem(SD, zero, 8, t2); mem(SD, zero, 16, t2); mem(SD, zero, 24, t2);
			li(t2, target);
			pair(k, t3, t2, 0);
		}
	/* LQC2 from the pattern (quadwords in mid-page and the page's last),
	 * and SQC2 of the register to s5 */
	for (i = 0; i < 16; i++)
	{
		mem(LQC2, 1, (int)(i < 15 ? 0x100 + 16 * i : 0xff0) - 0x1000, s1);
		mem(SQC2, 1, 0, s5);
		addiu(s5, s5, 16);
	}
	/* the loads again, through V_LOAD, results at s4 */
	for (k = 0; k < 2; k++)
		for (i = 0; i < s_noffs; i++)
		{
			li(t1, 0xDEADBEEFu);
			pair(k, t1, s2, (int)s_offs[i] - 0x1000);
			mem(SD, t1, 0, s4);
			addiu(s4, s4, 8);
		}
	/* the stores through V_STORE, one at a time: clear, store, then read
	 * the 32 bytes back through the TLB into s4's buffer */
	for (k = 2; k < 4; k++)
		for (i = 0; i < s_noffs; i++)
		{
			const u32 target = V_STORE + s_offs[i];
			const u32 lo = (target & ~7u) - 8;
			li(t2, lo);
			mem(SD, zero, 0, t2); mem(SD, zero, 8, t2); mem(SD, zero, 16, t2); mem(SD, zero, 24, t2);
			li(t5, target);
			pair(k, t3, t5, 0);
			mem(LD, t6, 0, t2); mem(SD, t6, 0, s4);
			mem(LD, t6, 8, t2); mem(SD, t6, 8, s4);
			mem(LD, t6, 16, t2); mem(SD, t6, 16, s4);
			mem(LD, t6, 24, t2); mem(SD, t6, 24, s4);
			addiu(s4, s4, 32);
		}
	w(JR_RA); nop();
	nwords = s_pc / 4 - PROG_ROM / 4;
	/* the pattern, page-aligned in the image, then the stored value, then
	 * the copy of its first page that V_LOAD maps and the filler after it */
	at_rom(ROM_BASE + PROG_ROM + PAT_OFF);
	for (i = 0; i < 0x2000; i += 4)
		w(pat_byte(i) | (pat_byte(i + 1) << 8) | (pat_byte(i + 2) << 16) | ((u32)pat_byte(i + 3) << 24));
	at_rom(ROM_BASE + PROG_ROM + PAT_OFF + 0x2000);
	w((u32)VAL0); w((u32)(VAL0 >> 32));
	at_rom(ROM_BASE + PROG_ROM + PAT_OFF + 0x3000);
	for (i = 0; i < 0x1000; i += 4)
		w(pat_byte(i) | (pat_byte(i + 1) << 8) | (pat_byte(i + 2) << 16) | ((u32)pat_byte(i + 3) << 24));
	for (i = 0; i < 0x1000; i += 4)
		w(0xA5A5A5A5u);
	nwords = s_pc / 4 - PROG_ROM / 4;

	at_rom(ROM_BASE);
	mfc0(k0, 15); srl(k0, k0, 8);
	branch(0x04, k0, zero, "iop"); nop(); /* beq */
	j("body"); nop();
	label("iop"); branch(0x04, zero, zero, "iop"); nop();

	at_rom(ROM_BASE + 0x4000);
	label("body");
	li(t0, 0x60400000); mtc0(t0, C0_STATUS); w(0x0000000F); /* CU1 | CU2 | BEV, kernel */
	li(t2, ROM_BASE + PROG_ROM); li(t3, PROG); li(t4, nwords);
	label("copy");
	mem(LW, t5, 0, t2); mem(SW, t5, 0, t3);
	addiu(t2, t2, 4); addiu(t3, t3, 4); addiu(t4, t4, -1);
	branch(0x05, t4, zero, "copy"); nop(); /* bne */
	w(0x0000000F); /* sync */
	li(s0, OUT);
	li(s1, PAT + 0x1000);
	li(t2, PAT + 0x2000); mem(LD, t3, 0, t2);
	for (i = 0; i < 48; i++)
		tlb(i, 0x7F000000u + i * 0x2000u, 0, 0);
	tlb(0, V_LOAD, PFN(PAT_PHYS + 0x3000) | V | D | G, PFN(PAT_PHYS + 0x1000) | V | D | G);
	tlb(1, V_STORE, PFN(STX0_PHYS) | V | D | G, PFN(STX1_PHYS) | V | D | G);
	mtc0(zero, C0_HI);
	li(s2, V_LOAD + 0x1000);
	li(s4, OUTV);
	li(s5, OUTQ);
	li(t9, PROG); w(RR(0x09, t9, 0, ra, 0)); nop(); /* jalr */

	lui(k1, 0xA00F);
	li(t0, 0x600DF00D); mem(SW, t0, 0xFF0, k1);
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
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_eeunalignrec.bin";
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
		fprintf(stderr, "usage: eeunalignrec <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft]\n");
		return 1;
	}
	s_cpu = argv[3];
	s_fastmem = argv[4];
	strcpy(s_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_dir);      tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_dir); tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eeunalignrec.bin", s_dir);
	build_bios();
	f = fopen(path, "wb");
	if (!f || fwrite(s_rom, 1, sizeof(s_rom), f) != sizeof(s_rom) || fclose(f))
	{
		fprintf(stderr, "eeunalignrec: cannot write %s\n", path);
		return 1;
	}

	h = tx_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eeunalignrec: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "eeunalignrec: core is missing a libretro export\n");
		return 2;
	}

	if (argc > 5 && !strcmp(argv[5], "soft"))
	{
		void (*soft)(void);
		TX_GET(soft, "ps2_audit_soft_protect");
		if (!soft)
		{
			fprintf(stderr, "eeunalignrec: core is missing ps2_audit_soft_protect\n");
			return 2;
		}
		soft();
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
		fprintf(stderr, "eeunalignrec: retro_load_game failed\n");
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
			fprintf(stderr, "eeunalignrec: core is missing ps2_audit_ee_game_started\n");
			return 2;
		}
		game_started();
	}
	for (frame = 0; frame < 10; frame++)
		run();

	ram = (const unsigned char*)get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	printf("done %08x\n", rd32(ram + 0xF0FF0));
	{
		unsigned k, i, j, wrong = 0, checked = 0;
		const unsigned char* out = ram + OUT_PHYS;
		for (k = 0; k < 2; k++)
			for (i = 0; i < s_noffs; i++, out += 8)
			{
				const unsigned size = kind_size(k);
				u64 want = 0, got = (u64)rd32(out) | ((u64)rd32(out + 4) << 32);
				for (j = 0; j < size; j++)
					want |= (u64)pat_byte(s_offs[i] + j) << (8 * j);
				if (size == 4)
					want = (u64)(s64)(s32)(u32)want;
				checked++;
				if (got != want && wrong++ < 5)
					printf("differs: %s at page offset %03x: %016llx, want %016llx\n", k ? "LWL/LWR" : "LDL/LDR",
						(unsigned)s_offs[i], (unsigned long long)got, (unsigned long long)want);
			}
		for (k = 2; k < 4; k++)
			for (i = 0; i < s_noffs; i++)
			{
				const unsigned size = kind_size(k);
				const u32 n = (k - 2) * s_noffs + i;
				const u32 target = STO_PHYS + n * 0x2000u + s_offs[i];
				const u32 lo = (target & ~7u) - 8;
				int bad = 0;
				for (j = 0; j < 32; j++)
				{
					const u32 a2 = lo + j;
					const u8 want = (a2 >= target && a2 < target + size) ? (u8)(VAL0 >> (8 * (a2 - target))) : 0;
					if (ram[a2] != want)
						bad = 1;
				}
				checked++;
				if (bad && wrong++ < 5)
					printf("differs: %s at page offset %03x\n", k == 2 ? "SDL/SDR" : "SWL/SWR", (unsigned)s_offs[i]);
			}
		/* the TLB runs: the loads as before, the stores as read back */
		out = ram + OUTV_PHYS;
		for (k = 0; k < 2; k++)
			for (i = 0; i < s_noffs; i++, out += 8)
			{
				const unsigned size = kind_size(k);
				u64 want = 0, got = (u64)rd32(out) | ((u64)rd32(out + 4) << 32);
				for (j = 0; j < size; j++)
					want |= (u64)pat_byte(s_offs[i] + j) << (8 * j);
				if (size == 4)
					want = (u64)(s64)(s32)(u32)want;
				checked++;
				if (got != want && wrong++ < 5)
					printf("differs: %s through the TLB at page offset %03x: %016llx, want %016llx\n",
						k ? "LWL/LWR" : "LDL/LDR", (unsigned)s_offs[i], (unsigned long long)got, (unsigned long long)want);
			}
		for (k = 2; k < 4; k++)
			for (i = 0; i < s_noffs; i++, out += 32)
			{
				const unsigned size = kind_size(k);
				const u32 target = V_STORE + s_offs[i];
				const u32 lo = (target & ~7u) - 8;
				int bad = 0;
				for (j = 0; j < 32; j++)
				{
					const u32 a2 = lo + j;
					const u8 want = (a2 >= target && a2 < target + size) ? (u8)(VAL0 >> (8 * (a2 - target))) : 0;
					if (out[j] != want)
						bad = 1;
				}
				checked++;
				if (bad && wrong++ < 5)
					printf("differs: %s through the TLB at page offset %03x\n", k == 2 ? "SDL/SDR" : "SWL/SWR",
						(unsigned)s_offs[i]);
			}
		out = ram + OUTQ_PHYS;
		for (i = 0; i < 16; i++, out += 16)
		{
			int bad = 0;
			for (j = 0; j < 16; j++)
				if (out[j] != pat_byte((i < 15 ? 0x100 + 16 * i : 0xff0) + j))
					bad = 1;
			checked++;
			if (bad && wrong++ < 5)
				printf("differs: LQC2/SQC2, quadword %u\n", i);
		}
		printf("checked %u\n", checked);
		printf("wrong %u\n", wrong);
	}
	unload_game();
	deinit_fn();
	return 0;
}
