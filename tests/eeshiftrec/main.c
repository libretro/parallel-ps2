/* eeshiftrec: EE constant shifts and masks, alone and in the pairs the
 * arm64 recompiler fuses into one bitfield move (aR5900ShiftPair.h), run by
 * the core and held to the EE's semantics.
 *
 * A synthetic BIOS copies a program into RAM and calls it once for each of
 * a few 64-bit values. The program runs every pair that fuses -- each from
 * another register and each in place (the "sll t1,t1,16; sra t1,t1,16"
 * idiom) -- a sample of pairs that do not, SLL/SRL/SRA alone at every
 * amount and ANDI over a spread of masks, storing each result. The harness
 * computes what the EE gives for each and compares.
 *
 * Usage: eeshiftrec <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft]
 *        prints "done", the results checked and those that differ. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#include <libretro.h>

#include "arm64/aR5900ShiftPair.h"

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
static void or_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x25, rs, rt, rd, 0)); }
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
#define JR_RA 0x03E00008u
#define SD 0x3F
#define LW 0x23
#define SW 0x2B

#define PROG_ROM 0x20000u   /* where the program sits in the ROM */
#define PROG 0x80200000u    /* and where it runs */
#define OUT 0x80800000u     /* results, a doubleword each */
#define OUT_PHYS 0x00800000u

static const u64 s_values[] = {0x0123456789abcdefull, 0xfedcba9876543210ull, 0xffffffff80000001ull, 0x000000008000ffffull};
#define N_VALUES (sizeof(s_values) / sizeof(s_values[0]))

/* One test: an optional copy of t0 to t1, then up to two ops */
typedef struct shift_test { u32 first, second; int in_place, single; } shift_test;
#define MAX_TESTS 40000
static shift_test s_tests[MAX_TESTS];
static unsigned s_ntests;

static const u32 s_functs[] = {0x00, 0x02, 0x03, 0x38, 0x3a, 0x3b, 0x3c, 0x3e, 0x3f};
#define N_FUNCTS (sizeof(s_functs) / sizeof(s_functs[0]))
#define N_MASKS 20
#define N_OPS (N_FUNCTS * 32 + N_MASKS)

static u32 mask_of(unsigned i)
{
	static const u32 other[4] = {0x0000, 0x00fe, 0x0ff0, 0x8000};
	return i < 16 ? (u32)(((u32)1 << (i + 1)) - 1) : other[i - 16];
}

static u32 op_of(unsigned i, u32 src, u32 dst)
{
	if (i < N_FUNCTS * 32)
		return RR(s_functs[i / 32], 0, src, dst, i % 32);
	return I(0x0C, src, dst, mask_of(i - N_FUNCTS * 32));
}

static void add_test(u32 first, u32 second, int in_place, int single)
{
	s_tests[s_ntests].first = first;
	s_tests[s_ntests].second = second;
	s_tests[s_ntests].in_place = in_place;
	s_tests[s_ntests].single = single;
	s_ntests++;
}

static void plan(void)
{
	unsigned i, j, k = 0;
	ee_shiftpair_field f;
	u32 src, dst;
	s_ntests = 0;
	for (i = 0; i < N_OPS; i++)
		for (j = 0; j < N_OPS; j++, k++)
		{
			const int fuses = ee_shiftpair_match(op_of(i, t0, t1), op_of(j, t1, t1), &f, &src, &dst);
			if (fuses)
			{
				add_test(op_of(i, t0, t1), op_of(j, t1, t1), 0, 0);
				add_test(op_of(i, t1, t1), op_of(j, t1, t1), 1, 0);
			}
			else if (k % 47 == 0)
				add_test(op_of(i, t0, t1), op_of(j, t1, t1), 0, 0);
		}
	for (i = 0; i < 3 * 32; i++)
		add_test(RR(s_functs[i / 32], 0, t0, t2, i % 32), 0, 0, 1);
	for (i = 0; i <= 0xffff; i += 97)
		add_test(I(0x0C, t0, t2, i), 0, 0, 1);
	for (i = 0; i < 16; i++)
		add_test(I(0x0C, t0, t2, mask_of(i)), 0, 0, 1);
}

/* The EE's result for one instruction, low 64 bits */
static u64 sext(u64 v, unsigned bits)
{
	const u64 sign = (u64)1 << (bits - 1);
	v &= (sign << 1) - 1;
	return (v ^ sign) - sign;
}

static u64 ee_run(u32 code, u64 x)
{
	const unsigned sa = (code >> 6) & 31;
	if ((code >> 26) == 0x0c)
		return x & (code & 0xffff);
	switch (code & 0x3f)
	{
		case 0x00: return sext((u64)((u32)x << sa), 32);
		case 0x02: return sext((u64)((u32)x >> sa), 32);
		case 0x03: return sext((u64)((s64)sext(x, 32) >> sa), 32);
		case 0x38: return x << sa;
		case 0x3a: return x >> sa;
		case 0x3b: return (u64)((s64)x >> sa);
		case 0x3c: return x << (sa + 32);
		case 0x3e: return x >> (sa + 32);
		default:   return (u64)((s64)x >> (sa + 32));
	}
}

static u64 expect(const shift_test* t, u64 x)
{
	const u64 a = ee_run(t->first, x);
	return t->single ? a : ee_run(t->second, a);
}

static void build_bios(void)
{
	unsigned i, nwords;
	memset(s_rom, 0, sizeof(s_rom));
	plan();

	/* The program: each test, its result stored at s0, s0 advanced */
	at_rom(ROM_BASE + PROG_ROM);
	for (i = 0; i < s_ntests; i++)
	{
		const shift_test* t = &s_tests[i];
		if (t->in_place)
			or_(t1, t0, zero);
		w(t->first);
		if (!t->single)
			w(t->second);
		mem(SD, t->single ? t2 : t1, 0, s0);
		addiu(s0, s0, 8);
	}
	w(JR_RA); nop();
	/* the values, after the code */
	for (i = 0; i < N_VALUES; i++)
	{
		w((u32)s_values[i]);
		w((u32)(s_values[i] >> 32));
	}
	nwords = s_pc / 4 - PROG_ROM / 4;

	at_rom(ROM_BASE);
	mfc0(k0, 15); srl(k0, k0, 8);
	branch(0x04, k0, zero, "iop"); nop(); /* beq */
	j("body"); nop();
	label("iop"); branch(0x04, zero, zero, "iop"); nop();

	at_rom(ROM_BASE + 0x4000);
	label("body");
	li(t0, 0x20400000); mtc0(t0, C0_STATUS); w(0x0000000F); /* CU1 | BEV, kernel */
	/* the program into RAM */
	li(t2, ROM_BASE + PROG_ROM); li(t3, PROG); li(t4, nwords);
	label("copy");
	mem(LW, t5, 0, t2); mem(SW, t5, 0, t3);
	addiu(t2, t2, 4); addiu(t3, t3, 4); addiu(t4, t4, -1);
	branch(0x05, t4, zero, "copy"); nop(); /* bne */
	w(0x0000000F); /* sync */
	/* run it once per value */
	li(s0, OUT);
	li(s1, PROG + (nwords - 2 * N_VALUES) * 4);
	addiu(s2, zero, (int)N_VALUES);
	label("value");
	mem(LD, t0, 0, s1);
	li(t9, PROG); w(RR(0x09, t9, 0, ra, 0)); nop(); /* jalr */
	addiu(s1, s1, 8); addiu(s2, s2, -1);
	branch(0x05, s2, zero, "value"); nop();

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
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_eeshiftrec.bin";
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
		fprintf(stderr, "usage: eeshiftrec <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft]\n");
		return 1;
	}
	s_cpu = argv[3];
	s_fastmem = argv[4];
	strcpy(s_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_dir);      tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_dir); tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eeshiftrec.bin", s_dir);
	build_bios();
	f = fopen(path, "wb");
	if (!f || fwrite(s_rom, 1, sizeof(s_rom), f) != sizeof(s_rom) || fclose(f))
	{
		fprintf(stderr, "eeshiftrec: cannot write %s\n", path);
		return 1;
	}

	h = tx_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eeshiftrec: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "eeshiftrec: core is missing a libretro export\n");
		return 2;
	}

	if (argc > 5 && !strcmp(argv[5], "soft"))
	{
		void (*soft)(void);
		TX_GET(soft, "ps2_audit_soft_protect");
		if (!soft)
		{
			fprintf(stderr, "eeshiftrec: core is missing ps2_audit_soft_protect\n");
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
		fprintf(stderr, "eeshiftrec: retro_load_game failed\n");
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
			fprintf(stderr, "eeshiftrec: core is missing ps2_audit_ee_game_started\n");
			return 2;
		}
		game_started();
	}
	for (frame = 0; frame < 10; frame++)
		run();

	ram = (const unsigned char*)get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	printf("done %08x\n", rd32(ram + 0xF0FF0));
	{
		unsigned v, i, wrong = 0;
		const unsigned char* out = ram + OUT_PHYS;
		for (v = 0; v < N_VALUES; v++)
			for (i = 0; i < s_ntests; i++, out += 8)
			{
				const u64 got = (u64)rd32(out) | ((u64)rd32(out + 4) << 32);
				const u64 want = expect(&s_tests[i], s_values[v]);
				if (got != want && wrong++ < 5)
					printf("differs: %08x %08x%s on %016llx: %016llx, want %016llx\n", (unsigned)s_tests[i].first,
						(unsigned)s_tests[i].second, s_tests[i].in_place ? " in place" : "",
						(unsigned long long)s_values[v], (unsigned long long)got, (unsigned long long)want);
			}
		printf("checked %u\n", (unsigned)(N_VALUES * s_ntests));
		printf("wrong %u\n", wrong);
	}
	unload_game();
	deinit_fn();
	return 0;
}
