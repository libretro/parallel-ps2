/* smcprot: code the EE rewrites, the same under the interpreter and the
 * recompilers -- with the host's page protection and with the vtlb's
 * software protection (the Switch 2's), which the recompiler must be told
 * of by every store and every DMA into a page it has compiled.
 *
 * A synthetic BIOS puts two routines in RAM, each "addiu vN, zero, imm;
 * jr ra; nop; nop", calls both 42 times and folds what they return into
 * two sums. Between calls it gives the first a new immediate, a different
 * way each time: a word store through kseg0, through kseg1, through a TLB
 * mapping; a doubleword store, a quadword one, a single byte; and once in
 * seven a data store to the same page with the code stored back unchanged.
 * The second is replaced every third call by an SPR DMA (fromSPR) out of
 * the scratchpad. Code that missed a rewrite returns the old immediate,
 * and the sums show it.
 *
 * Usage: smcprot <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft]
 *        prints the sums and the model's; build.sh compares the runs. */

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
static void andi(unsigned rt, unsigned rs, unsigned imm) { w(I(0x0C, rs, rt, imm)); }
static void addiu(unsigned rt, unsigned rs, int imm) { w(I(0x09, rs, rt, (unsigned)imm)); }
static void li(unsigned rt, unsigned v) { lui(rt, v >> 16); ori(rt, rt, v & 0xFFFF); }
static void addu(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x21, rs, rt, rd, 0)); }
static void or_(unsigned rd, unsigned rs, unsigned rt) { w(RR(0x25, rs, rt, rd, 0)); }
static void sll(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x00, zero, rt, rd, sa)); }
static void srl(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x02, zero, rt, rd, sa)); }
static void dsll32(unsigned rd, unsigned rt, unsigned sa) { w(RR(0x3C, zero, rt, rd, sa)); }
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

#define LW 0x23
#define LQ 0x1E
#define SB 0x28
#define SW 0x2B
#define SD 0x3F
#define SQ 0x1F

#define N_CALLS 42
#define R1 0x80100000u /* the first routine; its page holds data too */
#define R2 0x80101000u /* the second, rewritten by DMA */
#define BUF 0x80180000u /* a quadword put together for SQ */
#define JR_RA 0x03E00008u
#define ADDIU_V0(i) (0x24020000u | ((i) & 0xFFFFu))
#define ADDIU_V1(i) (0x24030000u | ((i) & 0xFFFFu))
#define SYNC_P 0x0000040Fu

static unsigned s_model0, s_model1;

static void jalr_to(unsigned addr) { li(t9, addr); w(RR(0x09, t9, 0, ra, 0)); nop(); }
/* acc = acc * 33 + r, in 32 bits */
static void fold(unsigned acc, unsigned r) { sll(t0, acc, 5); addu(acc, t0, acc); addu(acc, acc, r); }
static void store_word(unsigned base, unsigned word) { li(t0, word); li(t1, base); mem(SW, t0, 0, t1); }

static void build_bios(void)
{
	/* (labels are kept by name pointer: one buffer each) */
	static char lbls[N_CALLS][16];
	unsigned i, imm1 = 11, imm2 = 5;

	memset(s_rom, 0, sizeof(s_rom));
	at_rom(ROM_BASE);
	mfc0(k0, 15); srl(k0, k0, 8);
	branch(0x04, k0, zero, "iop"); nop(); /* beq */
	j("body"); nop();
	label("iop"); branch(0x04, zero, zero, "iop"); nop();

	at_rom(ROM_BASE + 0x4000);
	label("body");
	li(t0, 0x20400000); mtc0(t0, C0_STATUS); w(0x0000000F); /* CU1 | BEV, kernel */
	mtc0(zero, C0_HI);
	for (i = 0; i < 48; i++)
		tlb(i, 0x7F000000u + i * 0x2000u, 0, 0);
	/* 0x20100000 onto the first routine's page */
	tlb(0, 0x20100000, PFN(0x00100000) | V | D | G, PFN(0x00101000) | V | D | G);
	/* the scratchpad, as a BIOS maps it: an entry with S set */
	tlb(1, 0x70000000, 0x80000000u | V | D | G, 0x80000000u | V | D | G);
	mtc0(zero, C0_HI);
	li(t0, 0xB000E000u); addiu(t1, zero, 1); mem(SW, t1, 0, t0); /* D_CTRL.DMAE */

	store_word(R1, ADDIU_V0(imm1)); store_word(R1 + 4, JR_RA); store_word(R1 + 8, 0); store_word(R1 + 12, 0);
	store_word(R2, ADDIU_V1(imm2)); store_word(R2 + 4, JR_RA); store_word(R2 + 8, 0); store_word(R2 + 12, 0);
	w(SYNC_P);
	addiu(s0, zero, 0); addiu(s1, zero, 0);

	s_model0 = s_model1 = 0;
	for (i = 0; i < N_CALLS; i++)
	{
		const unsigned next = (i * 37u + 101u) & 0x7FFFu;
		jalr_to(R1); fold(s0, v0);
		jalr_to(R2); fold(s1, v1);
		s_model0 = s_model0 * 33u + (unsigned)(int)(short)imm1;
		s_model1 = s_model1 * 33u + (unsigned)(int)(short)imm2;

		switch (i % 7)
		{
			case 0: store_word(R1, ADDIU_V0(next)); imm1 = next; break;
			case 1: store_word(0xA0000000u | (R1 & 0x1FFFFFFFu), ADDIU_V0(next)); imm1 = next; break;
			case 2: /* doubleword: the immediate and the return */
				li(t0, ADDIU_V0(next)); li(t2, JR_RA); dsll32(t2, t2, 0); or_(t2, t2, t0);
				li(t1, R1); mem(SD, t2, 0, t1); imm1 = next; break;
			case 3: /* quadword: the whole routine */
				store_word(BUF, ADDIU_V0(next)); store_word(BUF + 4, JR_RA); store_word(BUF + 8, 0); store_word(BUF + 12, 0);
				li(t1, BUF); mem(LQ, t3, 0, t1); li(t1, R1); mem(SQ, t3, 0, t1); imm1 = next; break;
			case 4: /* one byte: the immediate's low byte */
				li(t1, R1); addiu(t0, zero, (int)(next & 0xFF)); mem(SB, t0, 0, t1);
				imm1 = (imm1 & 0xFF00u) | (next & 0xFFu); break;
			case 5: /* data on the code's page, then the code as it is */
				store_word(R1 + 0x800, 0x12340000u | i); store_word(R1, ADDIU_V0(imm1)); break;
			default: /* through the TLB */
				store_word(0x20100000u, ADDIU_V0(next)); imm1 = next; break;
		}
		if (i % 3 == 0)
		{
			/* the second routine anew, by DMA from the scratchpad */
			const unsigned next2 = (i * 53u + 7u) & 0x7FFFu;
			store_word(0x70000000u, ADDIU_V1(next2)); store_word(0x70000004u, JR_RA);
			store_word(0x70000008u, 0); store_word(0x7000000Cu, 0);
			li(t1, 0xB000D000u);
			li(t0, R2 & 0x1FFFFFFFu); mem(SW, t0, 0x10, t1); /* MADR */
			addiu(t0, zero, 1);        mem(SW, t0, 0x20, t1); /* QWC */
			mem(SW, zero, 0x80, t1);                          /* SADR */
			li(t0, 0x100);             mem(SW, t0, 0x00, t1); /* CHCR.STR */
			sprintf(lbls[i], "dma%u", i);
			label(lbls[i]);
			mem(LW, t0, 0x00, t1); andi(t0, t0, 0x100);
			branch(0x05, t0, zero, lbls[i]); nop(); /* bne: until it is done */
			imm2 = next2;
		}
		w(SYNC_P);
	}

	lui(k1, 0xA00F);
	mem(SW, s0, 0x00, k1); mem(SW, s1, 0x04, k1);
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
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_smcprot.bin";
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
		fprintf(stderr, "usage: smcprot <core> <scratch dir> <Interpreter|Recompiler> <fastmem enabled|disabled> [soft]\n");
		return 1;
	}
	s_cpu = argv[3];
	s_fastmem = argv[4];
	strcpy(s_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_dir);      tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_dir); tx_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_smcprot.bin", s_dir);
	build_bios();
	f = fopen(path, "wb");
	if (!f || fwrite(s_rom, 1, sizeof(s_rom), f) != sizeof(s_rom) || fclose(f))
	{
		fprintf(stderr, "smcprot: cannot write %s\n", path);
		return 1;
	}

	h = tx_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "smcprot: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "smcprot: core is missing a libretro export\n");
		return 2;
	}

	if (argc > 5 && !strcmp(argv[5], "soft"))
	{
		void (*soft)(void);
		TX_GET(soft, "ps2_audit_soft_protect");
		if (!soft)
		{
			fprintf(stderr, "smcprot: core is missing ps2_audit_soft_protect\n");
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
		fprintf(stderr, "smcprot: retro_load_game failed\n");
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
			fprintf(stderr, "smcprot: core is missing ps2_audit_ee_game_started\n");
			return 2;
		}
		game_started();
	}
	for (frame = 0; frame < 10; frame++)
		run();

	ram = (const unsigned char*)get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	printf("done %08x\n", rd32(ram + 0xF0FF0));
	printf("sums %08x %08x\n", rd32(ram + 0xF0000), rd32(ram + 0xF0004));
	printf("model %08x %08x\n", s_model0, s_model1);
	unload_game();
	deinit_fn();
	return 0;
}
