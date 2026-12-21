/* vu0sweep: VU0 macro-mode (COP2) arithmetic from the shipping x86 or
 * arm64 recompiler against the interpreter, which is the reference
 * model (byte-exact against the console on every #197 VU0ACC row).
 *
 * Each op runs 2000 random operand pairs as one EE program: LQC2 the
 * two operands (and, for the multiply-adds, ACC through VADDAx with
 * vf0.x = 0), clear the sticky STATUS bits, run the op on all four
 * lanes, store the result and fold its four words, MAC, STATUS and CLIP
 * into a checksum. The recompiler and the interpreter must agree.
 *
 * Pass 1, the default options: the ops the recompiler emits exactly
 * whatever the options (VMAX/VMINI, the conversions, VABS, VCLIP). The
 * add/sub and multiply families multiply and add on the host there and
 * are not held, by design (the VU Accurate Add/Sub and VU Exact Multiply
 * options trade speed for it).
 * Pass 2, those two options and VU Exact Divide on: every op, the
 * add/sub and multiply families included.
 *
 * Both passes also hold VDIV to four console rows (VU1DIVR, issue #197)
 * and VMULx to five (ACC649, RDM819, BCN614): the interpreter always,
 * the recompiler for VDIV always (off, it picks the divider's likelier
 * last digit, which these rows and eight more held here get right) and
 * for VMULx with Exact Multiply on.
 *
 * Operands mix ordinary values with zeros, denormals, exponent 255 and
 * the mantissa ends, and in two pairs of three one operand's low mantissa
 * half is clear; the conversions from integer get integers of every
 * width.
 *
 * Usage: vu0sweep <path-to-core> <scratch-dir> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <libretro.h>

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
typedef void ee_prep_t(const unsigned*, unsigned);
typedef void ee_exec_t(int, unsigned char*, unsigned);

static char s_system_dir[1024];
static const char* s_exact_mul = "disabled";
static const char* s_addsub    = "disabled";
static const char* s_exact_div = "disabled";

/* GetProcAddress already returns a function pointer; POSIX dlsym returns
 * an object pointer, copied across as lrps2_smoke does. */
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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_vu0sweep.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))               var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))             var->value = "Recompiler";
			else if (!strcmp(var->key, "pcsx2_vu_exact_mul"))       var->value = s_exact_mul;
			else if (!strcmp(var->key, "pcsx2_vu_accurate_addsub")) var->value = s_addsub;
			else if (!strcmp(var->key, "pcsx2_vu_exact_div"))       var->value = s_exact_div;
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

/* A 4MB image the core's BIOS scan accepts: the reset vector branches to
 * itself, the ROMDIR follows at 0x1000 (RESET covers the vector page,
 * ROMDIR covers its own entries) and ROMVER holds a USA console version
 * string. */
static int xp_write_bios(const char* path)
{
	static unsigned char rom[4 * 1024 * 1024];
	FILE* f;
	memset(rom, 0, sizeof(rom));
	xp_put32(rom + 0, 0x1000FFFFu); /* b . */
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

#define MTC0(rt, rd)  ((0x10u << 26) | (0x04u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define STATUS_CU012  0x70400000u /* CU0, CU1, CU2, BEV */
#define IO_GPR8       140
#define IO_GPR9       148
#define IO_GPR10      156
#define IO_SIZE       172

static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}



static int s_failures;

/* EE and COP2 encodings the programs are made of */
#define R_(op, rs, rt, rd, sa, fn) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | \
	((unsigned)(rd) << 11) | ((unsigned)(sa) << 6) | (unsigned)(fn))
#define I_(op, rs, rt, imm) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | ((unsigned)(imm) & 0xffffu))
#define LW(rt, off, base)   I_(0x23, base, rt, off)
#define ADDIU(rt, rs, imm)  I_(0x09, rs, rt, imm)
#define BNE(rs, rt, off)    I_(0x05, rs, rt, off)
#define BEQ(rs, rt, off)    I_(0x04, rs, rt, off)
#define SLL(rd, rt, sa)     R_(0, 0, rt, rd, sa, 0x00)
#define ADDU(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x21)
#define SUBU(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x23)
#define OR(rd, rs, rt)      R_(0, rs, rt, rd, 0, 0x25)
#define LUI(rt, imm)        I_(0x0F, 0, rt, imm)
#define ORI(rt, rs, imm)    I_(0x0D, rs, rt, imm)
#define MTC1(rt, fs)        R_(0x11, 0x04, rt, fs, 0, 0)
#define MFC1(rt, fs)        R_(0x11, 0x00, rt, fs, 0, 0)
#define ADD_S(fd, fs, ft)   R_(0x11, 0x10, ft, fs, fd, 0x00)
#define LQC2(vf, off, base) I_(0x36, base, vf, off)
#define SQC2(vf, off, base) I_(0x3E, base, vf, off)
#define CFC2(rt, rd)        R_(0x12, 0x02, rt, rd, 0, 0)
#define CTC2(rt, rd)        R_(0x12, 0x06, rt, rd, 0, 0)
/* upper ops: fd = fs op ft; special2 ops: ft = op fs */
#define V1(fn, dest, ft, fs, fd) (0x4A000000u | ((unsigned)(dest) << 21) | ((unsigned)(ft) << 16) | \
	((unsigned)(fs) << 11) | ((unsigned)(fd) << 6) | (unsigned)(fn))
#define V2(op, dest, ft, fs) (0x4A000000u | ((unsigned)(dest) << 21) | ((unsigned)(ft) << 16) | \
	((unsigned)(fs) << 11) | (((unsigned)(op) >> 2) << 6) | 0x3Cu | ((unsigned)(op) & 3u))

/* One EE program per run, so the recompiler is reset once per run: r8
 * points at the data after the code (the scratch page, kseg0, 16-byte
 * aligned for LQC2/SQC2), r9 to r11 come back as results. */
static unsigned s_prog[32768];
static unsigned s_np;
static void xp_emit(unsigned w) { s_prog[s_np++] = w; }
/* A program ends spinning on itself: the interpreter steps a fixed count
 * and the recompiler runs to a cycle budget, both generous, so neither
 * may run off into the data after the code. */
static void xp_end(void)
{
	xp_emit(0);
	xp_emit(BEQ(0, 0, -1));
	xp_emit(0);
	xp_emit(0);
}

static void xp_exec(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned words, unsigned budget,
	unsigned r9_in, unsigned* r9, unsigned* r10, unsigned* r11)
{
	static const unsigned cu2[] = { MTC0(10, 12), 0, 0, 0, 0 };
	unsigned char io[IO_SIZE];
	/* Status.CU2 first, on its own: a Status write brings the next event
	 * test forward, which would end a looping program's run early */
	memset(io, 0, sizeof(io));
	xp_put32(io + IO_GPR10, STATUS_CU012);
	ee_prep(cu2, 5);
	ee_exec(interp, io, 5);
	memset(io, 0, sizeof(io));
	xp_put32(io + IO_GPR8, 0x81000000u + s_np * 4);
	xp_put32(io + IO_GPR8 + 4, 0xFFFFFFFFu);
	xp_put32(io + IO_GPR9, r9_in);
	ee_prep(s_prog, words);
	ee_exec(interp, io, budget);
	*r9  = xp_get32(io + IO_GPR9);
	*r10 = xp_get32(io + IO_GPR10);
	*r11 = xp_get32(io + IO_GPR10 + 8);
}

/* n operand pairs through one op (vf4 = vf1 op vf2, or ft = vf4 for the
 * special2 ops; with acc, ACC = vf3 + 0 first), every 48 bytes: a, b, the
 * ACC operand. STATUS's sticky bits are cleared before each, and vf4 is
 * loaded with the ACC operand so masked lanes are defined. r11 comes
 * back a checksum of the result words, MAC, STATUS and CLIP (all set to
 * known values at the start, so their history is the run's own). */
static unsigned xp_vsweep(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned word, int acc,
	const unsigned* q, unsigned n, unsigned* last)
{
	unsigned i, loop, r9, r10, r11, base, j;
	s_np = 0;
	xp_emit(OR(11, 0, 0));
	/* Start from known flags: CLIP keeps the last four results, and the
	 * ops that set no MAC or STATUS (VCLIP, the conversions, VMAX/VMINI)
	 * would show whatever the previous program left */
	xp_emit(CTC2(0, 18));
	xp_emit(V1(0x2C, 15, 0, 0, 5)); /* VSUB.xyzw vf5, vf0, vf0: zero flags */
	loop = s_np;
	xp_emit(LQC2(1, 0, 8));
	xp_emit(LQC2(2, 16, 8));
	if (acc) { xp_emit(LQC2(3, 32, 8)); xp_emit(V2(0x3C, 0xF, 0, 3)); } /* VADDAx.xyzw ACC, vf3, vf0x */
	xp_emit(CTC2(0, 16));
	xp_emit(LQC2(4, 32, 8));
	xp_emit(word);
	xp_emit(SQC2(4, 0, 8));
	xp_emit(CFC2(1, 17));
	xp_emit(CFC2(2, 16));
	xp_emit(CFC2(3, 18));
	for (j = 0; j < 7; j++)
	{
		if (j < 4) xp_emit(LW(4, j * 4, 8)); else xp_emit(OR(4, j - 3, 0));
		xp_emit(SLL(12, 11, 5));
		xp_emit(SUBU(12, 12, 11));
		xp_emit(ADDU(11, 12, 4));
	}
	xp_emit(ADDIU(9, 9, -1));
	xp_emit(BNE(9, 0, loop - (s_np + 1)));
	xp_emit(ADDIU(8, 8, 48));
	xp_emit(OR(9, 4, 0));
	xp_emit(OR(10, 1, 0));
	xp_end();
	while (s_np & 3) xp_emit(0);
	base = s_np;
	for (i = 0; i < 12 * n; i++)
		s_prog[base + i] = q[i];
	xp_exec(ee_prep, ee_exec, interp, base + 12 * n, n * 400 + 64, n, &r9, &r10, &r11);
	if (last) { last[0] = r9; last[1] = r10; }
	return r11;
}

/* VDIV Q, vf1x, vf2x; VWAITQ; Q back in r9 */
static unsigned xp_vdiv(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned a, unsigned b)
{
	unsigned r9, r10, r11, base, i;
	s_np = 0;
	xp_emit(LQC2(1, 0, 8));
	xp_emit(LQC2(2, 16, 8));
	xp_emit(0x4A0003BCu | (2u << 16) | (1u << 11)); /* VDIV Q, vf1x, vf2x */
	xp_emit(0x4A0003BFu);                          /* VWAITQ */
	xp_emit(CFC2(9, 22));
	xp_end();
	while (s_np & 3) xp_emit(0);
	base = s_np;
	for (i = 0; i < 4; i++)
	{
		s_prog[base + i] = a;
		s_prog[base + 4 + i] = b;
	}
	xp_exec(ee_prep, ee_exec, interp, base + 8, 400, 0, &r9, &r10, &r11);
	return r9;
}

/* The EE's live registers across the divider: GPRs and FPU registers
 * the recompiler keeps in host registers, dirtied before VDIV, VSQRT and
 * VRSQRT in macro mode and used after, folded into r11 with Q in r9.
 * With VU Exact Divide on, each of the three is a C call from the middle
 * of the EE's block, and every host register it may touch has to come
 * back as it was. */
static void xp_vdivlive(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned* q, unsigned* sum)
{
	static const unsigned char gprs[12] = { 2, 3, 4, 5, 6, 7, 12, 13, 14, 15, 24, 25 };
	unsigned r10, base, i, k;
	s_np = 0;
	xp_emit(OR(11, 0, 0));
	for (k = 0; k < 12; k++)
	{
		const unsigned v = 0x3F800000u + k * 0x00123457u;
		xp_emit(LUI(gprs[k], v >> 16));
		xp_emit(ORI(gprs[k], gprs[k], v & 0xFFFFu));
		if (k < 8) xp_emit(MTC1(gprs[k], k));
	}
	xp_emit(LQC2(1, 0, 8));
	xp_emit(LQC2(2, 16, 8));
	for (i = 0; i < 3; i++)
	{
		for (k = 0; k < 8; k++)  xp_emit(ADD_S(k, k, (k + 1) & 7));
		for (k = 0; k < 12; k++) xp_emit(ADDU(gprs[k], gprs[k], gprs[(k + 5) % 12]));
		xp_emit(i == 0 ? (0x4A0003BCu | (2u << 16) | (1u << 11))   /* VDIV Q, vf1x, vf2x */
		      : i == 1 ? (0x4A0003BDu | (2u << 16))                /* VSQRT Q, vf2x */
		               : (0x4A0003BEu | (2u << 16) | (1u << 11))); /* VRSQRT Q, vf1x, vf2x */
		xp_emit(0x4A0003BFu);                                    /* VWAITQ */
	}
	for (k = 0; k < 8; k++)  xp_emit(ADD_S(k, k, (k + 3) & 7));
	for (k = 0; k < 12; k++) xp_emit(ADDU(gprs[k], gprs[k], gprs[(k + 7) % 12]));
	for (k = 0; k < 20; k++)
	{
		if (k < 8) xp_emit(MFC1(1, k)); else xp_emit(OR(1, gprs[k - 8], 0));
		xp_emit(SLL(12, 11, 5));
		xp_emit(SUBU(12, 12, 11));
		xp_emit(ADDU(11, 12, 1));
	}
	xp_emit(CFC2(9, 22));
	xp_end();
	while (s_np & 3) xp_emit(0);
	base = s_np;
	for (i = 0; i < 4; i++)
	{
		s_prog[base + i] = 0x40400000u;     /* 3 */
		s_prog[base + 4 + i] = 0x40E00000u; /* 7 */
	}
	xp_exec(ee_prep, ee_exec, interp, base + 8, 2000, 0, q, &r10, sum);
}

/* VMULx.xyzw vf4, vf1, vf2x; vf4.x back in r9 */
static unsigned xp_vmulx(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned fs, unsigned ft)
{
	unsigned r9, r10, r11, base, i;
	s_np = 0;
	xp_emit(LQC2(1, 0, 8));
	xp_emit(LQC2(2, 16, 8));
	xp_emit(V1(0x18, 15, 2, 1, 4));
	xp_emit(SQC2(4, 32, 8));
	xp_emit(LW(9, 32, 8));
	xp_end();
	while (s_np & 3) xp_emit(0);
	base = s_np;
	for (i = 0; i < 4; i++)
	{
		s_prog[base + i] = fs;
		s_prog[base + 4 + i] = ft;
		s_prog[base + 8 + i] = 0;
	}
	xp_exec(ee_prep, ee_exec, interp, base + 12, 400, 0, &r9, &r10, &r11);
	return r9;
}

static unsigned s_rng = 0x2545F491u;
static unsigned xp_rand(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 17;
	s_rng ^= s_rng << 5;
	return s_rng;
}

/* An operand: mostly ordinary, with zeros, denormals, exponent 255 and
 * the mantissa ends mixed in */
static unsigned xp_operand(void)
{
	const unsigned r = xp_rand(), sign = r & 0x80000000u;
	unsigned exp = 100 + (r >> 8) % 56, man = xp_rand() & 0x7FFFFFu;
	switch ((r >> 20) % 16)
	{
		case 0: exp = 0; break;
		case 1: exp = 0; man = 0; break;
		case 2: exp = 255; break;
		case 3: man = 0; break;
		case 4: man = 0x7FFFFFu; break;
		case 5: exp = 1 + (r >> 4) % 254; break;
		default: break;
	}
	return sign | (exp << 23) | man;
}

int main(int argc, char** argv)
{
	static const struct { const char* name; unsigned word; int acc, ints, always; } ops[] = {
		{ "VADD",    V1(0x28, 15, 2, 1, 4), 0, 0, 0 },
		{ "VSUB",    V1(0x2C, 15, 2, 1, 4), 0, 0, 0 },
		{ "VMUL",    V1(0x2A, 15, 2, 1, 4), 0, 0, 0 },
		{ "VADDx",   V1(0x00, 15, 2, 1, 4), 0, 0, 0 },
		{ "VMULw",   V1(0x1B, 15, 2, 1, 4), 0, 0, 0 },
		{ "VMADD",   V1(0x29, 15, 2, 1, 4), 1, 0, 0 },
		{ "VMSUB",   V1(0x2D, 15, 2, 1, 4), 1, 0, 0 },
		{ "VOPMSUB", V1(0x2E, 14, 2, 1, 4), 1, 0, 0 },
		{ "VMAX",    V1(0x2B, 15, 2, 1, 4), 0, 0, 1 },
		{ "VMINI",   V1(0x2F, 15, 2, 1, 4), 0, 0, 1 },
		{ "VMAXy",   V1(0x11, 15, 2, 1, 4), 0, 0, 1 },
		{ "VMINIz",  V1(0x16, 15, 2, 1, 4), 0, 0, 1 },
		{ "VITOF0",  V2(0x10, 15, 4, 1), 0, 1, 1 },
		{ "VITOF4",  V2(0x11, 15, 4, 1), 0, 1, 1 },
		{ "VITOF12", V2(0x12, 15, 4, 1), 0, 1, 1 },
		{ "VITOF15", V2(0x13, 15, 4, 1), 0, 1, 1 },
		{ "VFTOI0",  V2(0x14, 15, 4, 1), 0, 0, 1 },
		{ "VFTOI4",  V2(0x15, 15, 4, 1), 0, 0, 1 },
		{ "VFTOI12", V2(0x16, 15, 4, 1), 0, 0, 1 },
		{ "VFTOI15", V2(0x17, 15, 4, 1), 0, 0, 1 },
		{ "VABS",    V2(0x1D, 15, 4, 1), 0, 0, 1 },
		{ "VCLIP",   V2(0x1F, 14, 2, 1), 0, 0, 1 },
	};
	static unsigned q[12 * 2000];
	const char* only = getenv("VU0SWEEP_ONLY"); /* one op (an emulated arm64 run) */
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game, *game_started;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	unsigned i, k, n_ops = 0;
	int pass;

	if (argc < 3)
	{
		fprintf(stderr, "usage: vu0sweep <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "vu0sweep: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_vu0sweep.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "vu0sweep: cannot write %s\n", path);
		return 1;
	}
	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "vu0sweep: cannot load %s\n", argv[1]);
		return 1;
	}
	set_environment = (retro_set_environment_t*)xp_sym(h, "retro_set_environment");
	init_fn         = (retro_simple_t*)xp_sym(h, "retro_init");
	deinit_fn       = (retro_simple_t*)xp_sym(h, "retro_deinit");
	unload_game     = (retro_simple_t*)xp_sym(h, "retro_unload_game");
	load_game       = (retro_load_game_t*)xp_sym(h, "retro_load_game");
	set_video       = (void (*)(retro_video_refresh_t))xp_sym(h, "retro_set_video_refresh");
	ee_prep         = (ee_prep_t*)xp_sym(h, "ps2_audit_ee_prep");
	ee_exec         = (ee_exec_t*)xp_sym(h, "ps2_audit_ee_exec");
	game_started    = (retro_simple_t*)xp_sym(h, "ps2_audit_ee_game_started");
	if (!set_environment || !init_fn || !deinit_fn || !unload_game || !load_game ||
		!set_video || !ee_prep || !ee_exec)
	{
		fprintf(stderr, "vu0sweep: core is missing an export\n");
		return 2;
	}
	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();

	for (pass = 0; pass < 2; pass++)
	{
		s_exact_mul = pass ? "enabled" : "disabled";
		s_addsub    = pass ? "enabled" : "disabled";
		s_exact_div = pass ? "enabled" : "disabled";
		if (!load_game(NULL))
		{
			fprintf(stderr, "vu0sweep: retro_load_game failed\n");
			return 3;
		}
		if (game_started)
			game_started();
		for (k = 0; k < sizeof(ops) / sizeof(ops[0]); k++)
		{
			const unsigned n = 2000;
			unsigned rec, itp;
			if (!pass && !ops[k].always)
				continue;
			if (only && strcmp(only, ops[k].name))
				continue;
			s_rng = 0x2545F491u + k;
			for (i = 0; i < 12 * n; i++)
				q[i] = xp_operand();
			/* a third of the pairs with one operand's low mantissa half
			 * clear, as quantized game data (1.0, powers of two) has:
			 * the multiplier's correction depends on it */
			for (i = 0; i < n; i++)
				if (i % 3)
				{
					unsigned j, *v = &q[12 * i + (i % 3 == 1 ? 0 : 4)];
					for (j = 0; j < 4; j++)
						v[j] &= ~0xFFFFu;
				}
			if (ops[k].ints)
				for (i = 0; i < n; i++)
				{
					q[12 * i + 0] = xp_rand();
					q[12 * i + 1] = xp_rand() >> (xp_rand() & 31);
					q[12 * i + 2] = 0u - (xp_rand() >> (xp_rand() & 31));
					q[12 * i + 3] = xp_rand() & 0xFFFFu;
				}
			rec = xp_vsweep(ee_prep, ee_exec, 0, ops[k].word, ops[k].acc, q, n, NULL);
			itp = xp_vsweep(ee_prep, ee_exec, 1, ops[k].word, ops[k].acc, q, n, NULL);
			n_ops++;
			if (rec != itp)
			{
				unsigned rl[2], il[2], bad = 0;
				for (i = 0; i < n; i++)
					if (xp_vsweep(ee_prep, ee_exec, 0, ops[k].word, ops[k].acc, q + 12 * i, 1, rl) !=
					    xp_vsweep(ee_prep, ee_exec, 1, ops[k].word, ops[k].acc, q + 12 * i, 1, il))
					{
						if (!bad)
							printf("       first at %u: a %08x %08x %08x %08x b %08x %08x %08x %08x ACC %08x %08x %08x %08x\n",
								i, q[12 * i], q[12 * i + 1], q[12 * i + 2], q[12 * i + 3], q[12 * i + 4], q[12 * i + 5],
								q[12 * i + 6], q[12 * i + 7], q[12 * i + 8], q[12 * i + 9], q[12 * i + 10], q[12 * i + 11]);
						bad++;
					}
				printf("  FAIL %s%s: %u of %u operand pairs differ\n", ops[k].name, pass ? " (exact options)" : "", bad, n);
				s_failures++;
			}
		}
		/* Console rows: TechBlackouTT's VU1DIVR captures on a retail
		 * SCPH-90001 Slim (issue #197), 1.0 / Ft in VU1 micro mode; the
		 * divider is VU0's too. The last one is the row that tells the
		 * model from round-to-nearest (3C864B8A). Then eight rows of
		 * the divider model where its last digit is the likelier one,
		 * truncated and one ulp up, in both of its quotient widths and
		 * with every sign: what VDIV without VU Exact Divide gets right
		 * (microVU_Lower.inl mVUdivRound). Both, every pass. */
		{
			static const unsigned divr[12][3] = {
				{ 0x3F800000u, 0x42800000u, 0x3C800000u }, { 0x3F800000u, 0x426C0000u, 0x3C8AD8F3u },
				{ 0x3F800000u, 0x42380000u, 0x3CB21643u }, { 0x3F800000u, 0x42740000u, 0x3C864B8Bu },
				{ 0xC227C491u, 0x405A021Bu, 0xC145011Cu }, /* 24-bit, truncated */
				{ 0xB8C1E9B2u, 0xB8E385E6u, 0x3F5A2EE3u }, /* 24-bit, truncated */
				{ 0x399E2F28u, 0xC0F6F356u, 0xB823FB19u }, /* 24-bit, +1 */
				{ 0xB938ED46u, 0xB87F483Fu, 0x40397263u }, /* 24-bit, +1 */
				{ 0xB954424Eu, 0xBD41EEF0u, 0x3B8C1866u }, /* 25-bit, truncated */
				{ 0x3AC2F094u, 0xC4BD98FFu, 0xB5839B46u }, /* 25-bit, truncated */
				{ 0xB8DF021Du, 0xBA104F3Eu, 0x3E45CDEBu }, /* 25-bit, +1 */
				{ 0x3F94A12Eu, 0xBF935298u, 0xBF8122B4u }, /* 25-bit, +1 */
			};
			for (k = 0; k < 12; k++)
			{
				const unsigned rq = xp_vdiv(ee_prep, ee_exec, 0, divr[k][0], divr[k][1]);
				const unsigned iq = xp_vdiv(ee_prep, ee_exec, 1, divr[k][0], divr[k][1]);
				if (rq != divr[k][2] || iq != divr[k][2])
				{
					printf("  FAIL VDIV %08x/%08x%s: %s %08x, recompiler %08x, interpreter %08x\n",
						divr[k][0], divr[k][1], pass ? " (exact options)" : "",
						k < 4 ? "console" : "model", divr[k][2], rq, iq);
					s_failures++;
				}
			}
		}
		/* The EE's registers across the divider's C calls in macro mode */
		{
			unsigned rq, rs, iq, is;
			xp_vdivlive(ee_prep, ee_exec, 0, &rq, &rs);
			xp_vdivlive(ee_prep, ee_exec, 1, &iq, &is);
			if ((pass && rq != iq) || rs != is)
			{
				printf("  FAIL EE registers across VDIV/VSQRT/VRSQRT%s: recompiler Q %08x sum %08x, interpreter Q %08x sum %08x\n",
					pass ? " (exact options)" : "", rq, rs, iq, is);
				s_failures++;
			}
		}
		/* Console rows: TechBlackouTT's ACC649, RDM819 and BCN614 captures
		 * on a retail SCPH-90001 Slim (issue #197), Fs times broadcast
		 * Ft.x in VU1 micro mode (MULAx and MULx); the multiplier is
		 * VU0's too. Three of the five are one below the chopped product,
		 * and two are the same operands the other way round, which are
		 * not: the order matters. The interpreter always; the recompiler
		 * with VU Exact Multiply on. */
		{
			static const unsigned mulr[5][3] = {
				{ 0x3E800000u, 0x3BFD6C4Bu, 0x3AFD6C4Au }, /* ACC649 R4 */
				{ 0x3E800000u, 0xB9E9DAC6u, 0xB8E9DAC5u }, /* RDM819 R0, R1 */
				{ 0xB9E9DAC6u, 0x3E800000u, 0xB8E9DAC6u }, /* RDM819 R2, R3 */
				{ 0x3F800000u, 0x3A9FF129u, 0x3A9FF128u }, /* BCN614 R0 */
				{ 0x3A9FF129u, 0x3F800000u, 0x3A9FF129u }, /* BCN614 R1 */
			};
			for (k = 0; k < 5; k++)
			{
				const unsigned rp = xp_vmulx(ee_prep, ee_exec, 0, mulr[k][0], mulr[k][1]);
				const unsigned ip = xp_vmulx(ee_prep, ee_exec, 1, mulr[k][0], mulr[k][1]);
				if ((pass && rp != mulr[k][2]) || ip != mulr[k][2])
				{
					printf("  FAIL VMULx %08x * %08x%s: console %08x, recompiler %08x, interpreter %08x\n",
						mulr[k][0], mulr[k][1], pass ? " (exact options)" : "", mulr[k][2], rp, ip);
					s_failures++;
				}
			}
		}
		unload_game();
	}
	printf("vu0sweep: %u op sweeps, 12 divides and 10 console multiplies, %d failures\n", n_ops, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
