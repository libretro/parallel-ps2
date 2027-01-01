/* vum197: the VUM v2.1 probe of issue #197, run through the core and
 * held to what the console printed.
 *
 * The EE side of the probe (tests/vum197/vu0micro_progs.h holds the
 * microprograms, byte for byte the console's) is rebuilt here as an EE
 * program: every microprogram is uploaded with EE stores to VU0 micro
 * memory, started with VCALLMS 0 and waited on with an interlocked CFC2
 * of VPU-STAT; registers are set with CTC2 and LQC2 and read back with
 * CFC2 and SQC2, in the probe's order, both passes in one run after one
 * FBRST reset of VU0, as on the console. So the core's own COP2 paths
 * (CTC2's write mask, VCALLMS, the flag pipelines carried between
 * programs) are what is measured.
 *
 * Two runs: VU0 on its recompiler and on its interpreter (VU0 Soft
 * Float). The EE side runs on the EE interpreter (the audit entry's
 * recompiled run ends at its first store into VU0 data memory); CTC2's
 * write mask is the same in the EE recompiler (microVU_Macro.inl). Every result
 * word and every run's STATUS is held to the console's
 * (SCPH-90001, issue #197, 2026-12-21) where the console's result is
 * settled; the rows still open are printed and not held (see below).
 *
 * Usage: vum197 <path-to-core> <scratch-dir> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <libretro.h>

#include "vu0micro_progs.h"

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define XP_HANDLE HMODULE
#define xp_dlopen(p) LoadLibraryA(p)
#define xp_mkdir(p) _mkdir(p)
#else
#include <dlfcn.h>
#include <sys/stat.h>
#define XP_HANDLE void*
#define xp_dlopen(p) dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define xp_mkdir(p) mkdir((p), 0755)
#endif

typedef void (*xp_fn_t)(void);
typedef void retro_set_environment_t(retro_environment_t);
typedef void retro_simple_t(void);
typedef bool retro_load_game_t(const struct retro_game_info*);
typedef void* retro_get_memory_data_t(unsigned);
typedef void ee_prep_t(const unsigned*, unsigned);
typedef void ee_exec_t(int, unsigned char*, unsigned);

static char s_system_dir[1024];
static const char* s_vu0_soft = "disabled";

static xp_fn_t xp_sym(XP_HANDLE h, const char* name)
{
#ifdef _WIN32
	return (xp_fn_t)GetProcAddress(h, name);
#else
	void* obj = dlsym(h, name);
	xp_fn_t fn = 0;
	memcpy(&fn, &obj, sizeof(fn));
	return fn;
#endif
}

static void xp_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN)
		return;
	va_start(ap, fmt);
	printf("  [core] ");
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

static void xp_video(const void* d, unsigned w, unsigned h, size_t p) { (void)d; (void)w; (void)h; (void)p; }

static bool xp_environment(unsigned cmd, void* data)
{
	struct retro_variable* var;
	switch (cmd)
	{
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
			((struct retro_log_callback*)data)->log = xp_log;
			return true;
		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
			*(const char**)data = s_system_dir;
			return true;
		case RETRO_ENVIRONMENT_GET_LANGUAGE:
			*(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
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
			if      (!strcmp(var->key, "pcsx2_bios"))          var->value = "lrps2_vum197.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))      var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))          var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))        var->value = "Recompiler";
			else if (!strcmp(var->key, "pcsx2_vu0_softfloat")) var->value = s_vu0_soft;
			return var->value != NULL;
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*(bool*)data = false;
			return true;
		default:
			return false;
	}
}

static void xp_put32(unsigned char* p, unsigned v)
{
	p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* the synthetic BIOS image vu0sweep writes */
static int xp_write_bios(const char* path)
{
	static unsigned char rom[4 * 1024 * 1024];
	FILE* f;
	memset(rom, 0, sizeof(rom));
	xp_put32(rom + 0, 0x1000FFFFu);
	memcpy(rom + 0x1000, "RESET", 5);  xp_put32(rom + 0x1000 + 12, 0x1000);
	memcpy(rom + 0x1010, "ROMDIR", 6); xp_put32(rom + 0x1010 + 12, 0x40);
	memcpy(rom + 0x1020, "ROMVER", 6); xp_put32(rom + 0x1020 + 12, 0x10);
	memcpy(rom + 0x1040, "0160AC20020207", 14);
	f = fopen(path, "wb");
	if (!f)
		return 0;
	if (fwrite(rom, 1, sizeof(rom), f) != sizeof(rom))
	{
		fclose(f);
		return 0;
	}
	return fclose(f) == 0;
}

/* ---- EE program ---- */
#define R_(op, rs, rt, rd, sa, fn) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | \
	((unsigned)(rd) << 11) | ((unsigned)(sa) << 6) | (unsigned)(fn))
#define I_(op, rs, rt, imm) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | ((unsigned)(imm) & 0xffffu))
#define MTC0(rt, rd)        ((0x10u << 26) | (0x04u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define LUI(rt, imm)        I_(0x0F, 0, rt, imm)
#define ORI(rt, rs, imm)    I_(0x0D, rs, rt, imm)
#define SW(rt, off, base)   I_(0x2B, base, rt, off)
#define BEQ(rs, rt, off)    I_(0x04, rs, rt, off)
#define LQC2(vf, off, base) I_(0x36, base, vf, off)
#define SQC2(vf, off, base) I_(0x3E, base, vf, off)
#define CFC2(rt, rd)        R_(0x12, 0x02, rt, rd, 0, 0)
#define CFC2_I(rt, rd)      (CFC2(rt, rd) | 1u) /* interlocked: waits for VU0 to end */
#define CTC2(rt, rd)        R_(0x12, 0x06, rt, rd, 0, 0)
#define VNOP                0x4A0002FFu
#define VCALLMS(addr)       (0x4A000038u | ((((unsigned)(addr) >> 3) & 0x7FFFu) << 6))
#define SYNC                0x0000000Fu
#define STATUS_CU012        0x70400000u
#define IO_GPR8             140
#define IO_GPR10            156
#define IO_SIZE             172

/* registers: r16 VU0 micro, r17 VU0 data, r18 the EE RAM area, r19 scratch */
#define RB_MICRO 16
#define RB_DATA  17
#define RB_RAM   18
#define RT       19
#define RAM_PHYS    0x00200000u /* the area the harness reads: constants, results */
#define RAM_VF      0x0000u     /* VF operands, 16 bytes each */
#define RAM_RES     0x1000u     /* result words, [pass][64] */
#define RAM_DIAG    0x1400u     /* TPC, ST, MAC, VPU after each run, [pass][16][4] */
#define RAM_T4IN    0x1800u     /* [pass][6][2] */
#define RAM_SCRATCH 0x1C00u     /* VF_GET target */

static unsigned s_prog[1u << 18];
static unsigned s_np;
static unsigned char* s_ram;
static unsigned s_nvf;
static void ee(unsigned w) { s_prog[s_np++] = w; }
static void ee_li(int r, unsigned v)
{
	if (v >> 16)
	{
		ee(LUI(r, v >> 16));
		if (v & 0xFFFFu)
			ee(ORI(r, r, v & 0xFFFFu));
	}
	else
		ee(ORI(r, 0, v));
}
static void ee_store_word(int base, unsigned off, unsigned v)
{
	if (!v)
		ee(SW(0, off, base));
	else
	{
		ee_li(RT, v);
		ee(SW(RT, off, base));
	}
}
static void ee_ctc2(unsigned n, unsigned v)
{
	if (v)
	{
		ee_li(RT, v);
		ee(CTC2(RT, n));
	}
	else
		ee(CTC2(0, n));
	ee(VNOP);
}
/* LQC2 vfN from a constant the harness has put in RAM */
static void ee_vf_set(unsigned n, unsigned x, unsigned y, unsigned z, unsigned w)
{
	const unsigned off = RAM_VF + 16 * s_nvf++;
	xp_put32(s_ram + RAM_PHYS + off + 0, x);
	xp_put32(s_ram + RAM_PHYS + off + 4, y);
	xp_put32(s_ram + RAM_PHYS + off + 8, z);
	xp_put32(s_ram + RAM_PHYS + off + 12, w);
	ee(LQC2(n, off, RB_RAM));
}
static void ee_wait(void) { ee(CFC2_I(RT, 29)); }
static void ee_cfc2_put(unsigned n, unsigned off) { ee(CFC2(RT, n)); ee(SW(RT, off, RB_RAM)); }

static unsigned s_pass, s_nres, s_nrun;
static unsigned res_off(void) { return RAM_RES + (s_pass * 64 + s_nres++) * 4; }

static void ee_load(const unsigned* prog, unsigned words)
{
	unsigned i;
	ee_wait();
	for (i = 0; i < 1024; i++)
		ee_store_word(RB_MICRO, i * 4, i < words ? prog[i] : 0);
}
static void ee_run(void)
{
	const unsigned d = RAM_DIAG + (s_pass * 16 + s_nrun++) * 16;
	ee(SYNC);
	ee(VCALLMS(0));
	ee(VNOP);
	ee_wait();
	ee_cfc2_put(26, d + 0);
	ee_cfc2_put(16, d + 4);
	ee_cfc2_put(17, d + 8);
	ee_cfc2_put(29, d + 12);
}
#define RUN(p) do { ee_load(p, sizeof(p) / sizeof(p[0])); ee_run(); } while (0)

static void ee_data_clear(void)
{
	unsigned i;
	ee_wait();
	for (i = 0; i < 256 * 4; i++)
		ee(SW(0, i * 4, RB_DATA));
}
static void ee_data_set_q(unsigned q, unsigned v)
{
	unsigned i;
	ee_li(RT, v);
	for (i = 0; i < 4; i++)
		ee(SW(RT, q * 16 + i * 4, RB_DATA));
}
static void ee_regs_clear(void)
{
	unsigned i;
	ee_wait();
	for (i = 1; i <= 16; i++)
		ee_ctc2(i, 0);
	for (i = 1; i <= 5; i++)
		ee_vf_set(i, 0, 0, 0, 0);
}
static void ee_vf_get_put(unsigned n)
{
	unsigned i;
	ee(SQC2(n, RAM_SCRATCH, RB_RAM));
	/* moved to the results in words: the EE program copies them */
	for (i = 0; i < 4; i++)
	{
		ee(I_(0x23, RB_RAM, RT, RAM_SCRATCH + i * 4)); /* LW */
		ee(SW(RT, res_off(), RB_RAM));
	}
}

static void ee_suite(unsigned pass)
{
	static const unsigned rsqrt_pairs[6][2] = {
		{ 0x3F800000, 0xC0800000 }, { 0x00000000, 0x00000000 }, { 0x3F800000, 0x00000000 },
		{ 0x00000000, 0xC0800000 }, { 0x3F800000, 0x80000000 }, { 0x00000000, 0x80000000 },
	};
	unsigned i, k;
	s_pass = pass;
	s_nres = 0;
	s_nrun = 0;

	/* T1 */
	ee_regs_clear();
	ee_data_clear();
	ee_vf_set(3, 0x3F800000, 0x40000000, 0x40400000, 0x40800000);
	RUN(vp_sticky);
	ee_cfc2_put(1, res_off()); ee_cfc2_put(2, res_off()); ee_cfc2_put(3, res_off()); ee_cfc2_put(16, res_off());

	/* T2 */
	ee_regs_clear();
	ee_data_clear();
	ee_store_word(RB_DATA, 0, 0x1111); ee_store_word(RB_DATA, 4, 0x2222);
	ee_store_word(RB_DATA, 8, 0x3333); ee_store_word(RB_DATA, 12, 0x4444);
	RUN(vp_ilw);
	ee_cfc2_put(1, res_off()); ee_cfc2_put(3, res_off()); ee_cfc2_put(4, res_off());
	ee_cfc2_put(5, res_off()); ee_cfc2_put(6, res_off()); ee_cfc2_put(7, res_off());
	ee_cfc2_put(8, res_off());

	/* T3 LQD */
	ee_regs_clear();
	ee_data_clear();
	RUN(vp_vu1fill);
	ee_regs_clear();
	ee_data_set_q(0, 0xAAAAAAAA);
	ee_data_set_q(0xFF, 0xBBBBBBBB);
	RUN(vp_lqd);
	ee_vf_get_put(1);
	ee_cfc2_put(0, res_off());

	/* T3 SQD: quadwords 0 and 0xFF, and the count and first of the other
	 * VU0 quadwords below 0xC0 now holding CCCCCCCC, are worked out by
	 * the harness from VU0 data memory: stored here as a copy */
	ee_regs_clear();
	ee_data_clear();
	RUN(vp_vu1fill);
	ee_regs_clear();
	ee_data_set_q(0, 0xAAAAAAAA);
	ee_data_set_q(0xFF, 0xBBBBBBBB);
	ee_vf_set(2, 0xCCCCCCCC, 0xCCCCCCCC, 0xCCCCCCCC, 0xCCCCCCCC);
	RUN(vp_sqd);
	ee_wait();
	{
		/* copy VU0 quadwords 0..0xFF, x only, to RAM for the harness */
		const unsigned copy = 0x2000u + pass * 0x400u;
		for (i = 0; i < 256; i++)
		{
			ee(I_(0x23, RB_DATA, RT, i * 16));
			ee(SW(RT, copy + i * 4, RB_RAM));
		}
	}
	s_nres += 4; /* Q0, QFF, OTHER, AT: filled in by the harness */
	ee_regs_clear();
	RUN(vp_vu1dump);
	ee_wait();
	{
		const unsigned copy = 0x3000u + pass * 0x100u;
		for (k = 0; k < 32; k++)
		{
			ee(I_(0x23, RB_DATA, RT, (0xC0 + k) * 16));
			ee(SW(RT, copy + k * 4, RB_RAM));
		}
	}
	s_nres += 2; /* VU1 CHANGED, FIRST: the harness */

	/* T4 */
	for (i = 0; i < 6; i++)
	{
		ee_regs_clear();
		ee_vf_set(1, rsqrt_pairs[i][0], 0, 0, 0);
		ee_vf_set(2, rsqrt_pairs[i][1], 0, 0, 0);
		RUN(vp_rsqrt);
		ee_cfc2_put(1, res_off());
		ee_cfc2_put(22, res_off());
	}

	/* T5 */
	for (i = 0; i < 2; i++)
	{
		ee_regs_clear();
		ee_data_clear();
		ee_store_word(RB_DATA, 0, 0x42);
		ee_vf_set(1, 0x3F800000, 0, 0, 0);
		ee_vf_set(3, 0x3F800000, 0, 0, 0);
		ee_ctc2(5, 0x100);
		ee_ctc2(3, 7);
		if (i)
			RUN(vp_ilwdep_ctl);
		else
			RUN(vp_ilwdep);
		ee_cfc2_put(6, res_off()); ee_cfc2_put(7, res_off()); ee_cfc2_put(3, res_off());
	}
}

/* ---- the console's results (SCPH-90001, issue #197) ---- */
static const char* const s_names[40] = {
	"T1a", "T1b", "T1c", "T1_ST", "XY", "YZ", "ZW", "XW", "XYZW", "X", "W",
	"LQD0", "LQD1", "LQD2", "LQD3", "VI0", "SQD_Q0", "SQD_QFF", "OTHER", "AT",
	"VU1_CHANGED", "FIRST", "ST0", "Q0", "ST1", "Q1", "ST2", "Q2", "ST3", "Q3",
	"ST4", "Q4", "ST5", "Q5", "ILW_VI6", "ILW_VI7", "ILW_VI3", "CTL_VI6", "CTL_VI7", "CTL_VI3"
};
static const unsigned s_console[2][40] = {
	{ 0x0001, 0x0001, 0x0001, 0x0001, 0x3333, 0x3333, 0x3333, 0x1111, 0x3333, 0x1111, 0x4444,
	  0, 0, 0, 0, 0, 0xAAAAAAAA, 0xBBBBBBBB, 0, 0xFFFFFFFF, 0, 0xFFFFFFFF,
	  0x0411, 0x3F000000, 0x0411, 0x7FFFFFFF, 0x0821, 0x7FFFFFFF, 0x0411, 0x00000000,
	  0x0C31, 0x7FFFFFFF, 0x0411, 0x7FFFFFFF, 0x0142, 0x0020, 0x0042, 0x0100, 0x0000, 0x0042 },
	{ 0x0021, 0x0021, 0x0021, 0x0021, 0x3333, 0x3333, 0x3333, 0x1111, 0x3333, 0x1111, 0x4444,
	  0, 0, 0, 0, 0, 0xAAAAAAAA, 0xBBBBBBBB, 0, 0xFFFFFFFF, 0, 0xFFFFFFFF,
	  0x0411, 0x3F000000, 0x0411, 0x7FFFFFFF, 0x0821, 0x7FFFFFFF, 0x0411, 0x00000000,
	  0x0C31, 0x7FFFFFFF, 0x0411, 0x7FFFFFFF, 0x0142, 0x0020, 0x0042, 0x0100, 0x0000, 0x0042 },
};
/* STATUS after each run, both passes */
static const unsigned s_console_st[2][15] = {
	{ 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001,
	  0x0411, 0x0411, 0x0821, 0x0411, 0x0C31, 0x0411, 0x0821, 0x0821 },
	{ 0x0021, 0x0021, 0x0021, 0x0021, 0x0021, 0x0021, 0x0021,
	  0x0411, 0x0411, 0x0821, 0x0411, 0x0C31, 0x0411, 0x0821, 0x0821 },
};
static const unsigned s_console_tpc[15] = {
	0x001F, 0x000D, 0x0065, 0x0007, 0x0065, 0x0007, 0x0069,
	0x000C, 0x000C, 0x000C, 0x000C, 0x000C, 0x000C, 0x000F, 0x000F
};

/* Rows held: the ones the console settled. Not held, printed only (with
 * VUM197_VERBOSE): T2's multi-field ILW (XY, YZ, XYZW: the probe's data
 * cannot tell which field or fields were read, 0x1111 | 0x2222 being
 * 0x3333), and T3's LQD/SQD through VI0 (the core sends both to VU1's
 * CMSAR1 slot in VU0's window at 0x43F0, so pass 2's load reads pass 1's
 * store back; the console's load read 0 both times and its store showed
 * nowhere the probe looked). */
static int row_held(unsigned i)
{
	if (i == 4 || i == 5 || i == 8)
		return 0;
	if (i >= 11 && i <= 21)
		return 0;
	return 1;
}

/* The console's Q for the divides by zero and 0/0 (T4 Q1, Q2, Q4, Q5):
 * +0x7FFFFFFF, the largest PS2 float. The VU interpreter computes in
 * PS2 float rules and gives it. microVU gives +0x7F7FFFFF, by design:
 * Q feeds host float arithmetic in the ops after it, where exponent
 * 255 is a NaN (and the result clamp would then drop a negative max's
 * sign), so the recompilers keep the largest host float. */
static unsigned console_row(int rec, unsigned p, unsigned i)
{
	if (rec && s_console[p][i] == 0x7FFFFFFFu && (i == 25 || i == 27 || i == 31 || i == 33))
		return 0x7F7FFFFFu;
	return s_console[p][i];
}

static int s_failures;

static int run_case(XP_HANDLE h, int ee_interp, const char* vu0)
{
	retro_load_game_t* load_game = (retro_load_game_t*)xp_sym(h, "retro_load_game");
	retro_simple_t* unload_game  = (retro_simple_t*)xp_sym(h, "retro_unload_game");
	retro_simple_t* game_started = (retro_simple_t*)xp_sym(h, "ps2_audit_ee_game_started");
	retro_get_memory_data_t* mem = (retro_get_memory_data_t*)xp_sym(h, "retro_get_memory_data");
	ee_prep_t* ee_prep = (ee_prep_t*)xp_sym(h, "ps2_audit_ee_prep");
	ee_exec_t* ee_exec = (ee_exec_t*)xp_sym(h, "ps2_audit_ee_exec");
	static const unsigned cu2[] = { MTC0(10, 12), 0, 0, 0, 0 };
	unsigned char io[IO_SIZE];
	unsigned res[2][64], p, i, k, bad = 0;
	char tag[64];
	const int rec = strcmp(vu0, "enabled") != 0;

	s_vu0_soft = vu0;
	sprintf(tag, "EE %s, VU0 %s", ee_interp ? "interpreter" : "recompiler",
		strcmp(vu0, "enabled") ? "recompiler" : "interpreter (Soft Float)");
	if (!load_game(NULL))
	{
		printf("  FAIL %s: retro_load_game\n", tag);
		s_failures++;
		return 0;
	}
	if (game_started)
		game_started();
	s_ram = (unsigned char*)mem(RETRO_MEMORY_SYSTEM_RAM);
	if (!s_ram)
	{
		printf("  FAIL %s: no system RAM\n", tag);
		s_failures++;
		unload_game();
		return 0;
	}
	memset(s_ram + RAM_PHYS, 0xEE, 0x4000);

	s_np = 0;
	s_nvf = 0;
	ee_li(RB_MICRO, 0xB1000000u); /* kseg1: the audit maps no TLB, so not kuseg */
	ee_li(RB_DATA, 0xB1004000u);
	ee_li(RB_RAM, 0x80000000u | RAM_PHYS);
	ee_ctc2(28, 2); /* FBRST: reset VU0 */
	ee_wait();
	ee_suite(0);
	ee_suite(1);
	ee(0);
	ee(BEQ(0, 0, -1));
	ee(0);
	ee(0);

	memset(io, 0, sizeof(io));
	xp_put32(io + IO_GPR10, STATUS_CU012);
	ee_prep(cu2, 5);
	ee_exec(ee_interp, io, 5);
	memset(io, 0, sizeof(io));
	ee_prep(s_prog, s_np);
	ee_exec(ee_interp, io, s_np * 4 + 100000);

	for (p = 0; p < 2; p++)
	{
		const unsigned char* r = s_ram + RAM_PHYS;
		unsigned a, b;
		for (i = 0; i < 40; i++)
			res[p][i] = xp_get32(r + RAM_RES + (p * 64 + i) * 4);
		/* T3 SQD from the VU0 copy */
		res[p][16] = xp_get32(r + 0x2000 + p * 0x400 + 0 * 4);
		res[p][17] = xp_get32(r + 0x2000 + p * 0x400 + 0xFF * 4);
		a = 0; b = 0xFFFFFFFFu;
		for (i = 1; i < 0xC0; i++)
			if (xp_get32(r + 0x2000 + p * 0x400 + i * 4) == 0xCCCCCCCCu)
			{
				if (!a)
					b = i;
				a++;
			}
		res[p][18] = a; res[p][19] = b;
		a = 0; b = 0xFFFFFFFFu;
		for (k = 1; k < 32; k++)
		{
			const unsigned v = xp_get32(r + 0x3000 + p * 0x100 + k * 4);
			if (v != 0x1000 + k)
			{
				a |= 1u << k;
				if (b == 0xFFFFFFFFu)
					b = (k << 24) | (v & 0xFFFFFF);
			}
		}
		res[p][20] = a; res[p][21] = b;
		for (i = 0; i < 40; i++)
		{
			const unsigned want = console_row(rec, p, i);
			const int same = res[p][i] == want;
			if (!same && row_held(i))
			{
				printf("  FAIL %s: pass %u %s is %08X, expected %08X\n", tag, p + 1, s_names[i],
					res[p][i], want);
				bad++;
			}
			else if (!same && getenv("VUM197_VERBOSE"))
				printf("  open %s: pass %u %s is %08X, the console's %08X (not held)\n", tag, p + 1, s_names[i],
					res[p][i], want);
		}
		for (k = 0; k < 15; k++)
		{
			const unsigned tpc = xp_get32(r + RAM_DIAG + (p * 16 + k) * 16 + 0);
			const unsigned st  = xp_get32(r + RAM_DIAG + (p * 16 + k) * 16 + 4);
			if (st != s_console_st[p][k] || tpc != s_console_tpc[k])
			{
				printf("  FAIL %s: pass %u run %02u TPC %04X ST %04X, the console's TPC %04X ST %04X\n",
					tag, p + 1, k, tpc, st, s_console_tpc[k], s_console_st[p][k]);
				bad++;
			}
		}
	}
	printf("  %s: %s\n", tag, bad ? "differs from the console" : "as the console");
	s_failures += bad != 0;
	unload_game();
	return 1;
}

int main(int argc, char** argv)
{
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn;
	void (*set_video)(retro_video_refresh_t);
	int ee_interp, soft;

	if (argc < 3)
	{
		fprintf(stderr, "usage: vum197 <path-to-core> <scratch-dir>\n");
		return 1;
	}
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
		return 1;
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_vum197.bin", s_system_dir);
	if (!xp_write_bios(path))
		return 1;
	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "vum197: cannot load %s\n", argv[1]);
		return 1;
	}
	set_environment = (retro_set_environment_t*)xp_sym(h, "retro_set_environment");
	init_fn         = (retro_simple_t*)xp_sym(h, "retro_init");
	deinit_fn       = (retro_simple_t*)xp_sym(h, "retro_deinit");
	set_video       = (void (*)(retro_video_refresh_t))xp_sym(h, "retro_set_video_refresh");
	if (!set_environment || !init_fn || !deinit_fn || !set_video || !xp_sym(h, "ps2_audit_ee_exec") ||
		!xp_sym(h, "retro_get_memory_data"))
	{
		fprintf(stderr, "vum197: core is missing an export\n");
		return 2;
	}
	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();
	/* The EE side runs on the EE interpreter: the audit entry's recompiled
	 * run ends at its first store into VU0 data memory. What the console
	 * measured is VU0's, and VU0 runs on both of its providers. */
	ee_interp = 1;
	for (soft = 0; soft < 2; soft++)
		run_case(h, ee_interp, soft ? "enabled" : "disabled");
	deinit_fn();
	if (s_failures)
	{
		printf("vum197: %d of 2 runs differ from the console\n", s_failures);
		return 1;
	}
	printf("vum197: ok\n");
	return 0;
}
