/* tlbproc: code run at one virtual address that the TLB maps to other
 * physical pages over time, the same under the interpreter and the
 * recompilers.
 *
 * PS2 Linux runs every process at the same user addresses, each in its
 * own pages, told apart by the ASID in EntryHi. A synthetic BIOS writes
 * small functions into several physical pages through kseg1 and calls
 * them through kuseg 0x00400000 as the TLB maps it: under two ASIDs in
 * turn, after TLBWI points the address at another page, after the code
 * in a page is rewritten through kseg0 and through another kuseg
 * address, and through a second address mapping the same page; and code
 * that returns its own address, its page mapped at other addresses in two
 * processes and at two in one. Each call
 * returns a value only its code gives, and the values are logged. Code a
 * recompiler compiled for one mapping and ran again for another shows as
 * the wrong value.
 *
 * Usage: tlbproc <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled>
 *        prints the results; build.sh compares the runs with the
 *        expected ones. */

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
#include <unistd.h> /* _exit; stdlib.h has it on Windows */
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
static void addiu(unsigned rt, unsigned rs, int imm) { w(I(0x09, rs, rt, (unsigned)imm)); }
static void li(unsigned rt, unsigned v) { lui(rt, v >> 16); ori(rt, rt, v & 0xFFFF); }
static void or_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x25, rs, rt, rd, 0)); }
static void srl(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x02, zero, rt, rd, sa)); }
static void mem(unsigned op, unsigned rt, int off, unsigned base) { w(I(op, base, rt, (unsigned)off)); }
static void mtc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (4u << 21) | (rt << 16) | (rd << 11)); }
static void mfc0(unsigned rt, unsigned rd) { w((0x10u << 26) | (rt << 16) | (rd << 11)); }
static void nop(void) { w(0); }
static void branch(unsigned op, unsigned rs, unsigned rt, const char* t) { fixup(0, t); w(I(op, rs, rt, 0)); }
static void j(const char* t) { fixup(1, t); w(0x02u << 26); }
static void jalr(unsigned rs) { w(RR(0x09, rs, zero, ra, 0)); }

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
#define V 2u
#define D 4u

#define PA_A 0x00200000u
#define PA_B 0x00300000u
#define PA_C 0x00500000u
#define VA_X 0x00400000u
#define VA_Y 0x00600000u
#define PA_D 0x00700000u
#define VA_Z1 0x00800000u
#define VA_Z2 0x00900000u
#define VA_Z3 0x00A00000u

/* A function at base (a kseg0, kseg1 or mapped address): v0 += k, with a
 * loop around it so it is worth compiling, and back. */
static void put_function(unsigned base, unsigned k)
{
	static const unsigned body[] = {
		0x24080003u,             /* addiu t0, zero, 3 */
		0x24420000u,             /* addiu v0, v0, k (k filled in) */
		0x2508FFFFu,             /* addiu t0, t0, -1 */
		0x1500FFFDu,             /* bnez t0, -3 */
		0x00000000u,             /* nop */
		0x03E00008u,             /* jr ra */
		0x00000000u};            /* nop */
	unsigned i;
	li(t8, base);
	for (i = 0; i < sizeof(body) / sizeof(body[0]); i++)
	{
		li(t7, i == 1 ? body[i] | k : body[i]);
		mem(SW, t7, (int)(4 * i), t8);
	}
	w(0x0000000F); /* sync */
}

/* A function whose v0 is the return address a BAL leaves in it: its own
 * address + 12, the address it is run at */
static void put_where_am_i(unsigned base)
{
	static const unsigned body[] = {
		0x03E05025u, /* or t2, ra, zero */
		0x04110001u, /* bal +1 */
		0x00000000u, /* nop */
		0x03E01025u, /* or v0, ra, zero */
		0x01400008u, /* jr t2 */
		0x00000000u  /* nop */
	};
	unsigned i;
	li(t8, base);
	for (i = 0; i < sizeof(body) / sizeof(body[0]); i++)
	{
		li(t7, body[i]);
		mem(SW, t7, (int)(4 * i), t8);
	}
	w(0x0000000F); /* sync */
}

/* A call to va under asid; v0 logged */
static void call(unsigned va, unsigned asid)
{
	addiu(t0, zero, (int)asid); mtc0(t0, C0_HI); w(0x0000000F);
	or_(v0, zero, zero);
	li(t9, va); jalr(t9); nop();
	mem(SW, v0, 0, s0); addiu(s0, s0, 4);
}

static void build_bios(void)
{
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

	/* No call is to fault: log the first exception and stop. */
	at_rom(ROM_BASE + 0x3000);
	label("handler");
	lui(k0, 0xA00F);
	mfc0(k1, C0_CAUSE); mem(SW, k1, 0xF00, k0);
	mfc0(k1, C0_EPC);   mem(SW, k1, 0xF04, k0);
	mfc0(k1, C0_BADV);  mem(SW, k1, 0xF08, k0);
	j("finish"); nop();

	at_rom(ROM_BASE + 0x4000);
	label("body");
	li(t0, 0x20400000); mtc0(t0, C0_STATUS); w(0x0000000F); /* CU1 | BEV, kernel */
	mtc0(zero, C0_HI);
	for (i = 0; i < 48; i++)
		tlb(i, 0x7F000000u + i * 0x2000u, 0, 0);
	li(s0, 0xA00F0000u);

	put_function(0xA0000000u | PA_A, 0x11);
	put_function(0xA0000000u | PA_B, 0x22);
	put_function(0xA0000000u | PA_C, 0x33);
	tlb(0, VA_X | 1, PFN(PA_A) | V | D, 0);
	tlb(1, VA_X | 2, PFN(PA_B) | V | D, 0);

	/* two processes at one address, in turn */
	for (i = 0; i < 3; i++)
	{
		call(VA_X, 1);
		call(VA_X, 2);
	}
	/* the first process's page swapped by TLBWI */
	tlb(0, VA_X | 1, PFN(PA_C) | V | D, 0);
	call(VA_X, 1);
	call(VA_X, 2);
	/* the page's code rewritten through kseg0 */
	put_function(0x80000000u | PA_C, 0x44);
	call(VA_X, 1);
	/* the second process's page also mapped at another address */
	tlb(2, VA_Y | 2, PFN(PA_A) | V | D, 0);
	call(VA_Y, 2);
	call(VA_X, 2);
	/* rewritten through that address, then run where the first maps it */
	addiu(t0, zero, 2); mtc0(t0, C0_HI); w(0x0000000F);
	put_function(VA_Y, 0x55);
	tlb(0, VA_X | 1, PFN(PA_A) | V | D, 0);
	call(VA_X, 1);
	call(VA_Y, 2);
	call(VA_X, 2);
	/* code that sees its address, its page mapped at one address in one
	 * process and another in the other, then at two in the same one */
	put_where_am_i(0xA0000000u | PA_D);
	tlb(3, VA_Z1 | 1, PFN(PA_D) | V | D, 0);
	tlb(4, VA_Z2 | 2, PFN(PA_D) | V | D, 0);
	call(VA_Z1, 1);
	call(VA_Z2, 2);
	call(VA_Z1, 1);
	call(VA_Z2, 2);
	tlb(5, VA_Z3 | 1, PFN(PA_D) | V | D, 0);
	call(VA_Z1, 1);
	call(VA_Z3, 1);
	call(VA_Z1, 1);
	call(VA_Z3, 1);

	label("finish");
	lui(k1, 0xA00F); li(t0, 0x600DF00D); mem(SW, t0, 0xFF0, k1);
	li(t0, 0xA00F0000u); w(RR(0x23, s0, t0, t0, 0)); srl(t0, t0, 2); mem(SW, t0, 0xFF4, k1); /* subu */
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
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_tlbproc.bin";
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
		fprintf(stderr, "usage: tlbproc <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled>\n");
		return 1;
	}
	s_cpu = argv[3];
	s_fastmem = argv[4];
	strcpy(s_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_dir);      tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_dir); tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_tlbproc.bin", s_dir);
	build_bios();
	f = fopen(path, "wb");
	if (!f || fwrite(s_rom, 1, sizeof(s_rom), f) != sizeof(s_rom) || fclose(f))
	{
		fprintf(stderr, "tlbproc: cannot write %s\n", path);
		return 1;
	}

	h = tx_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "tlbproc: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "tlbproc: core is missing a libretro export\n");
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
		fprintf(stderr, "tlbproc: retro_load_game failed\n");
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
			fprintf(stderr, "tlbproc: core is missing ps2_audit_ee_game_started\n");
			return 2;
		}
		game_started();
	}
	for (frame = 0; frame < 10; frame++)
		run();

	ram = (const unsigned char*)get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	printf("done %08x\n", rd32(ram + 0xF0FF0));
	printf("exception cause %08x epc %08x badv %08x\n", rd32(ram + 0xF0F00), rd32(ram + 0xF0F04),
		rd32(ram + 0xF0F08));
	n = rd32(ram + 0xF0FF4);
	printf("calls %u\n", n);
	for (k = 0; k < n && k < 64; k++)
		printf("call %2u v0 %08x\n", k, rd32(ram + 0xF0000 + 4 * k));
	fflush(stdout);
	/* A core that ran the wrong code may not stop its EE to unload: the
	 * results are out, and the comparison fails on them. */
	if (rd32(ram + 0xF0FF0) != 0x600DF00Du)
		_exit(1);
	unload_game();
	deinit_fn();
	return 0;
}
