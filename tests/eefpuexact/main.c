/* eefpuexact: the EE FPU's arithmetic from the shipping recompiler, held
 * to the console and to the interpreter: MUL.S, DIV.S, SQRT.S, RSQRT.S,
 * the MULA/MADD/MSUB family, ADD/SUB(A).S, MAX/MIN.S, the compares and
 * the conversions.
 *
 * The console rows are imblackouthd-cloud's captures on a retail
 * SCPH-90001 Slim (libretro/parallel-ps2 issue #197, the EEFRONT,
 * EEFRONT2, EEACOV, EEDIV and EESQRT probes): the instruction word, Fs,
 * Ft (for SQRT.S the loaded F0, Ft), the result, FCR31 before and after.
 * Every result and flag below is physical output; some rows' inputs were
 * derived controls, not game operands, as the probes' README records.
 * The multiplier drops a bit the true product keeps, so MUL.S can come
 * out one lower and depends on the operands' order; DIV.S and SQRT.S
 * are an ulp under the host's at times.
 *
 * The rows run through the recompiler with the EE accurate FPU option on
 * (the default: iFPUd.c, with the exact-arithmetic thunk) and with the
 * soft float option, and through the interpreter: each must give the
 * console's result and FCR31 flags. The fast path with the accurate
 * option off is the host's arithmetic and is not held to them.
 *
 * Then random operands, biased to the rare products the multiplier
 * corrects, the zeros, denormals and exponent 255: the recompiler with
 * the accurate option on must match the interpreter bit for bit, result
 * and FCR31 (a DIV.S or RSQRT.S by zero aside, whose result the
 * recompiler keeps a host float). The MADD family gets a random ACC too, loaded with ADDA.S
 * before the op and, for MULA/MADDA/MSUBA, read back with MADD.S; the
 * first differing operand set is printed.
 *
 * Usage: eefpuexact <path-to-core> <scratch-dir>
 * EEFPUEXACT_FUZZ=n sets the random ops per op (6000). */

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
static const char* s_ee_accurate = "enabled";
static const char* s_soft = "disabled";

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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_eefpuexact.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))               var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))             var->value = "Recompiler";
			else if (!strcmp(var->key, "pcsx2_ee_accurate_fpu"))    var->value = s_ee_accurate;
			else if (!strcmp(var->key, "pcsx2_fpu_softfloat"))      var->value = s_soft;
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
#define STATUS_CU01   0x30400000u /* CU0, CU1, BEV */
#define IO_GPR8       140
#define IO_GPR9       148
#define IO_GPR10      156
#define IO_SIZE       172

static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}



struct xp_row
{
	const char* id;
	unsigned word, fs, ft, result, before, after;
};

static const struct xp_row s_rows[] = {
	{ "EEFRONT R0", 0x460C0842u, 0x3F800000u, 0x3D4CCCCDu, 0x3D4CCCCCu, 0x01800001u, 0x01800001u },
	{ "EEFRONT R1", 0x460C0842u, 0x3D4CCCCDu, 0x3F800000u, 0x3D4CCCCDu, 0x01800001u, 0x01800001u },
	{ "EEFRONT R2", 0x46000841u, 0x3F000000u, 0x3CCCCCCDu, 0x3EF33334u, 0x01000001u, 0x01000001u },
	{ "EEFRONT R3", 0x46006301u, 0x3F6CCCCDu, 0x3D99999Au, 0x3F59999Au, 0x01000001u, 0x01000001u },
	{ "EEFRONT R4", 0x46040840u, 0x3C03126Fu, 0x3E800000u, 0x3E841893u, 0x01000001u, 0x01000001u },
	{ "EEFRONT R5", 0x46040840u, 0x3C03126Fu, 0x3F466666u, 0x3F4872AFu, 0x01000001u, 0x01000001u },
	{ "EEFRONT R6", 0x46000843u, 0x42B60000u, 0x44000000u, 0x3E360000u, 0x01000001u, 0x01000001u },
	{ "EEFRONT R7", 0x46020003u, 0x41C00000u, 0x43E00000u, 0x3D5B6DB7u, 0x01000001u, 0x01000001u },
	{ "EEFRONT R8", 0x46020843u, 0x41800000u, 0x43E00000u, 0x3D124925u, 0x01000001u, 0x01000001u },
	{ "EEFRONT2 R0", 0x46001D03u, 0x3F800000u, 0x44000000u, 0x3B000000u, 0x01000001u, 0x01000001u },
	{ "EEFRONT2 R1", 0x46011643u, 0x3F800000u, 0x43E00000u, 0x3B124925u, 0x01000001u, 0x01000001u },
	{ "EEFRONT2 R2", 0x46000802u, 0xBF000000u, 0x3D4CCCCCu, 0xBCCCCCCBu, 0x01800001u, 0x01800001u },
	{ "EEFRONT2 R3", 0x46010001u, 0x3F4CCCCDu, 0x3E4CCCCDu, 0x3F19999Au, 0x01000001u, 0x01000001u },
	{ "EEACOV R00", 0x461918C2u, 0x41C00000u, 0x3B124925u, 0x3D5B6DB7u, 0x01000001u, 0x01000001u },
	{ "EEACOV R01", 0x46000802u, 0x3F000000u, 0x3D4CCCCCu, 0x3CCCCCCBu, 0x01800001u, 0x01800001u },
	{ "EEACOV R02", 0x46000840u, 0x3E4CCCCDu, 0x3E99999Au, 0x3F000000u, 0x01000001u, 0x01000001u },
	{ "EEACOV R03", 0x461918C2u, 0x3B124925u, 0x41C00000u, 0x3D5B6DB7u, 0x01000001u, 0x01000001u },
	{ "EEACOV R04", 0x461918C2u, 0xC1C00000u, 0x3B124925u, 0xBD5B6DB7u, 0x01000001u, 0x01000001u },
	{ "EEACOV R05", 0x461918C2u, 0x41C00000u, 0x3B124926u, 0x3D5B6DB8u, 0x01000001u, 0x01000001u },
	{ "EEACOV R06", 0x46000802u, 0x3D4CCCCCu, 0x3F000000u, 0x3CCCCCCCu, 0x01800001u, 0x01800001u },
	{ "EEACOV R07", 0x46000802u, 0x3D4CCCCCu, 0xBF000000u, 0xBCCCCCCCu, 0x01800001u, 0x01800001u },
	{ "EEACOV R08", 0x46000802u, 0x3F000000u, 0x3D4CCCCDu, 0x3CCCCCCCu, 0x01800001u, 0x01800001u },
	{ "EEACOV R09", 0x46000840u, 0x3E4CCCCFu, 0x3E99999Au, 0x3F000000u, 0x01000001u, 0x01000001u },
	{ "EEACOV R10", 0x46010001u, 0x40000000u, 0x3F4CCCCDu, 0x3F99999Au, 0x01000001u, 0x01000001u },
	{ "EEACOV R11", 0x46010001u, 0x3F800000u, 0x3D4CCCCDu, 0x3F733334u, 0x01000001u, 0x01000001u },
	{ "EEACOV R12", 0x46020840u, 0x3E000000u, 0x3D5B6DB7u, 0x3E36DB6Du, 0x01000001u, 0x01000001u },
	{ "EEACOV R13", 0x46170843u, 0x42740000u, 0x43800000u, 0x3E740000u, 0x01000001u, 0x01000001u },
	{ "EEACOV R14", 0x46140842u, 0x41980000u, 0x3B000000u, 0x3D180000u, 0x01000001u, 0x01000001u },
	{ "EEACOV R15", 0x46000883u, 0x3ECCCCCDu, 0x3F99999Au, 0x3EAAAAAAu, 0x01000001u, 0x01000001u },
	{ "EEACOV R16", 0x46011082u, 0x3F400000u, 0x437F0000u, 0x433F4000u, 0x01000001u, 0x01000001u },
	{ "EEDIV R00", 0x46020003u, 0x3F800000u, 0x3E169A3Au, 0x40D99458u, 0x01800001u, 0x01800001u },
	{ "EEDIV R01", 0x46051103u, 0x3F800000u, 0x3F7EF2DBu, 0x3F808721u, 0x01800001u, 0x01800001u },
	{ "EEDIV R02", 0x46020003u, 0x3F800000u, 0x40400000u, 0x3EAAAAABu, 0x01000001u, 0x01000001u },
	{ "EEDIV R03", 0x460D6003u, 0x3F800000u, 0xC1200000u, 0xBDCCCCCDu, 0x01000001u, 0x01000001u },
	{ "EEDIV R04", 0x46010003u, 0x4BA2A173u, 0x44B48000u, 0x4666A7FFu, 0x01000001u, 0x01000001u },
	{ "EEDIV R05", 0x46000883u, 0x3ECCCCCDu, 0x40400000u, 0x3E088888u, 0x01000001u, 0x01000001u },
	{ "EEDIV R06", 0x46001D03u, 0x3F800000u, 0x44000000u, 0x3B000000u, 0x01000001u, 0x01000001u },
	{ "EEDIV R07", 0x46020003u, 0x3F800000u, 0x40400000u, 0x3EAAAAABu, 0x01800001u, 0x01800001u },
	{ "EEDIV R08", 0x46020003u, 0xBF800000u, 0x40400000u, 0xBEAAAAABu, 0x01000001u, 0x01000001u },
	{ "EEDIV R09", 0x46011643u, 0x3F800000u, 0x43E00000u, 0x3B124925u, 0x01000001u, 0x01000001u },
	{ "EESQRT R00", 0x46000004u, 0x3F7FFFFEu, 0x3F7FFFFEu, 0x3F7FFFFFu, 0x01800001u, 0x01800001u },
	{ "EESQRT R01", 0x46000004u, 0x4666A7FFu, 0x4666A7FFu, 0x42F2FF78u, 0x01000001u, 0x01000001u },
	{ "EESQRT R02", 0x46000004u, 0x3F7FFFFEu, 0x3F7FFFFEu, 0x3F7FFFFFu, 0x01000001u, 0x01000001u },
	{ "EESQRT R03", 0x46000004u, 0x4666A7FFu, 0x4666A7FFu, 0x42F2FF78u, 0x01800001u, 0x01800001u },
	{ "EESQRT R04", 0x46000004u, 0x3F7FFFFDu, 0x3F7FFFFDu, 0x3F7FFFFEu, 0x01800001u, 0x01800001u },
	{ "EESQRT R05", 0x46000004u, 0x3F7FFFFFu, 0x3F7FFFFFu, 0x3F7FFFFFu, 0x01800001u, 0x01800001u },
	{ "EESQRT R06", 0x46000004u, 0x4666A7FEu, 0x4666A7FEu, 0x42F2FF78u, 0x01000001u, 0x01000001u },
	{ "EESQRT R07", 0x46000004u, 0x00000000u, 0x00000000u, 0x00000000u, 0x01000001u, 0x01000001u },
	{ "EESQRT R08", 0x46000004u, 0x80000000u, 0x80000000u, 0x00000000u, 0x01000001u, 0x01020041u },
	{ "EESQRT R09", 0x46010004u, 0x40800000u, 0x41C80000u, 0x40A00000u, 0x01800001u, 0x01800001u },
	{ "EESQRT R10", 0x46150584u, 0x41C80000u, 0x40800000u, 0x40000000u, 0x01000001u, 0x01000001u },
	{ "EESQRT R11", 0x46000004u, 0x3FC00000u, 0x3FC00000u, 0x3F9CC471u, 0x01000001u, 0x01000001u },
	{ "EESQRT R12", 0x46000004u, 0x40000000u, 0x40000000u, 0x3FB504F3u, 0x01000001u, 0x01000001u },
	/* ps2autotests tests/cpu/ee_fpu/convert.expected (console output, not
	 * #197): CVT.S.W f1, f1 truncates; all but ceffffff come out
	 * higher rounded to nearest. Ft is not read; FCR31 untouched. */
	{ "CONVERT 7fffffff", 0x46800860u, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x4EFFFFFFu, 0x01000001u, 0x01000001u },
	{ "CONVERT 4effffff", 0x46800860u, 0x4EFFFFFFu, 0x4EFFFFFFu, 0x4E9DFFFFu, 0x01000001u, 0x01000001u },
	{ "CONVERT ceffffff", 0x46800860u, 0xCEFFFFFFu, 0xCEFFFFFFu, 0xCE440000u, 0x01000001u, 0x01000001u },
	{ "CONVERT 3fc147ae", 0x46800860u, 0x3FC147AEu, 0x3FC147AEu, 0x4E7F051Eu, 0x01000001u, 0x01000001u },
};

static int s_failures;

/* EE encodings the programs below are made of */
#define R_(op, rs, rt, rd, sa, fn) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | \
	((unsigned)(rd) << 11) | ((unsigned)(sa) << 6) | (unsigned)(fn))
#define I_(op, rs, rt, imm) (((unsigned)(op) << 26) | ((unsigned)(rs) << 21) | ((unsigned)(rt) << 16) | ((unsigned)(imm) & 0xffffu))
#define LW(rt, off, base)   I_(0x23, base, rt, off)
#define LWC1(ft, off, base) I_(0x31, base, ft, off)
#define LUI(rt, imm)        I_(0x0F, 0, rt, imm)
#define ORI(rt, rs, imm)    I_(0x0D, rs, rt, imm)
#define ADDIU(rt, rs, imm)  I_(0x09, rs, rt, imm)
#define BNE(rs, rt, off)    I_(0x05, rs, rt, off)
#define BEQ(rs, rt, off)    I_(0x04, rs, rt, off)
#define MFC1(rt, fs)        R_(0x11, 0x00, rt, fs, 0, 0)
#define CFC1(rt, fs)        R_(0x11, 0x02, rt, fs, 0, 0)
#define CTC1(rt, fs)        R_(0x11, 0x06, rt, fs, 0, 0)
#define SLL(rd, rt, sa)     R_(0, 0, rt, rd, sa, 0x00)
#define MOVN(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x0B)
#define ADDU(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x21)
#define SUBU(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x23)
#define AND(rd, rs, rt)     R_(0, rs, rt, rd, 0, 0x24)
#define OR(rd, rs, rt)      R_(0, rs, rt, rd, 0, 0x25)
#define XOR(rd, rs, rt)     R_(0, rs, rt, rd, 0, 0x26)
#define SLTU(rd, rs, rt)    R_(0, rs, rt, rd, 0, 0x2B)
#define FLAGMASK      0x0083F078u /* C, I, D, O, U, SI, SD, SO, SU */

/* Each run is one EE program, so the recompiler is reset once per run
 * (which is what makes an emulated arm64 run bearable): r8 points at
 * the data after the code (the scratch page, kseg0), r9 to r11 come
 * back as results. */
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
	static const unsigned cu1[] = { MTC0(10, 12), 0, 0, 0, 0 };
	unsigned char io[IO_SIZE];
	/* Status.CU1 first, on its own: a Status write brings the next event
	 * test forward, which would end a looping program's run early */
	memset(io, 0, sizeof(io));
	xp_put32(io + IO_GPR10, STATUS_CU01);
	ee_prep(cu1, 5);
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

/* The console rows, straight-line: each sets FCR31, loads its operands,
 * runs its own instruction word, then counts a miss into r10 (result or
 * FCR31 flags) and leaves its index in r9. Returns the misses. */
static unsigned xp_rows(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned* last_bad)
{
	const unsigned n = sizeof(s_rows) / sizeof(s_rows[0]);
	unsigned i, r9, r10, r11, base;
	s_np = 0;
	xp_emit(OR(10, 0, 0));
	xp_emit(LUI(13, FLAGMASK >> 16));
	xp_emit(ORI(13, 13, FLAGMASK & 0xffffu));
	for (i = 0; i < n; i++)
	{
		const struct xp_row* r = &s_rows[i];
		const unsigned ft = (r->word >> 16) & 31, fs = (r->word >> 11) & 31, fd = (r->word >> 6) & 31;
		const unsigned o = i * 20;
		xp_emit(LW(3, o + 12, 8));
		xp_emit(CTC1(3, 31));
		xp_emit(LWC1(fs, o + 0, 8));
		xp_emit(LWC1(ft, o + 4, 8));
		xp_emit(r->word);
		xp_emit(MFC1(4, fd));
		xp_emit(CFC1(5, 31));
		xp_emit(LW(1, o + 8, 8));
		xp_emit(LW(2, o + 16, 8));
		xp_emit(XOR(6, 4, 1));
		xp_emit(XOR(7, 5, 2));
		xp_emit(AND(7, 7, 13));
		xp_emit(OR(6, 6, 7));
		xp_emit(SLTU(6, 0, 6));
		xp_emit(ADDU(10, 10, 6));
		xp_emit(ADDIU(12, 0, i));
		xp_emit(MOVN(9, 12, 6));
	}
	xp_end();
	base = s_np;
	for (i = 0; i < n; i++)
	{
		s_prog[base + i * 5 + 0] = s_rows[i].fs;
		s_prog[base + i * 5 + 1] = s_rows[i].ft;
		s_prog[base + i * 5 + 2] = s_rows[i].result;
		s_prog[base + i * 5 + 3] = s_rows[i].before;
		s_prog[base + i * 5 + 4] = s_rows[i].after;
	}
	xp_exec(ee_prep, ee_exec, interp, base + n * 5, s_np * 8 + 64, 0xFFFFFFFFu, &r9, &r10, &r11);
	*last_bad = r9;
	return r10;
}

/* n operand triples through one op, FCR31 cleared before each: a
 * checksum of every result and FCR31 in r11. The op is fd = f1, fs = f1,
 * ft = f2; with acc_in, ACC = f3 first (ADDA.S f3, f4 with f4 = +0);
 * with acc_out the result is ACC, read back with MADD.S f5, f4, f4 after
 * FCR31 is taken. */
#define MTC1(rt, fs)        R_(0x11, 0x04, rt, fs, 0, 0)
#define COP1S(fn, ft, fs, fd) R_(0x11, 0x10, ft, fs, fd, fn)
static unsigned xp_sweep(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned word,
	int acc_in, int acc_out, const unsigned* triples, unsigned n, unsigned* last)
{
	unsigned i, loop, r9, r10, r11, base;
	s_np = 0;
	xp_emit(OR(11, 0, 0));
	xp_emit(MTC1(0, 4));
	loop = s_np;
	xp_emit(LWC1(1, 0, 8));
	xp_emit(LWC1(2, 4, 8));
	if (acc_in)
	{
		xp_emit(LWC1(3, 8, 8));
		xp_emit(COP1S(0x18, 4, 3, 0)); /* ADDA.S f3, f4 */
	}
	xp_emit(CTC1(0, 31));
	xp_emit(word);
	xp_emit(CFC1(5, 31));
	if (acc_out)
	{
		xp_emit(COP1S(0x1c, 4, 4, 5)); /* MADD.S f5, f4, f4 */
		xp_emit(MFC1(4, 5));
	}
	else
		xp_emit(MFC1(4, 1));
	xp_emit(SLL(12, 11, 5));
	xp_emit(SUBU(12, 12, 11));
	xp_emit(ADDU(11, 12, 4));
	xp_emit(SLL(12, 11, 5));
	xp_emit(SUBU(12, 12, 11));
	xp_emit(ADDU(11, 12, 5));
	xp_emit(ADDIU(9, 9, -1));
	xp_emit(BNE(9, 0, loop - (s_np + 1)));
	xp_emit(ADDIU(8, 8, 12)); /* delay slot */
	xp_emit(OR(9, 4, 0));     /* the last result and FCR31, for a report */
	xp_emit(OR(10, 5, 0));
	xp_end();
	base = s_np;
	for (i = 0; i < 3 * n; i++)
		s_prog[base + i] = triples[i];
	xp_exec(ee_prep, ee_exec, interp, base + 3 * n, n * 200 + 64, n, &r9, &r10, &r11);
	if (last)
	{
		last[0] = r9;
		last[1] = r10;
	}
	return r11;
}

/* The first triple the two disagree on, by halving, and what each gives */
static void xp_first_miss(ee_prep_t* ee_prep, ee_exec_t* ee_exec, unsigned word, int acc_in, int acc_out,
	const unsigned* triples, unsigned n)
{
	unsigned lo = 0, hi = n, rl[2], il[2];
	while (hi - lo > 1)
	{
		const unsigned mid = (lo + hi) / 2;
		if (xp_sweep(ee_prep, ee_exec, 0, word, acc_in, acc_out, triples, mid, NULL) !=
		    xp_sweep(ee_prep, ee_exec, 1, word, acc_in, acc_out, triples, mid, NULL))
			hi = mid;
		else
			lo = mid;
	}
	xp_sweep(ee_prep, ee_exec, 0, word, acc_in, acc_out, triples + 3 * lo, 1, rl);
	xp_sweep(ee_prep, ee_exec, 1, word, acc_in, acc_out, triples + 3 * lo, 1, il);
	printf("       first at %u: Fs %08x Ft %08x ACC %08x: recompiler %08x FCR31 %08x, interpreter %08x FCR31 %08x\n",
		lo, triples[3 * lo], triples[3 * lo + 1], triples[3 * lo + 2], rl[0], rl[1], il[0], il[1]);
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
	static const struct { const char* name; unsigned word; int acc_in, acc_out; } ops[] = {
		{ "MUL.S",   0x46020842u, 0, 0 }, /* MUL.S f1, f1, f2 */
		{ "DIV.S",   0x46020843u, 0, 0 }, /* DIV.S f1, f1, f2 */
		{ "SQRT.S",  0x46020844u, 0, 0 }, /* SQRT.S f1, f2 */
		{ "MULA.S",  0x4602081Au, 0, 1 }, /* MULA.S f1, f2 */
		{ "MADD.S",  0x4602085Cu, 1, 0 }, /* MADD.S f1, f1, f2 */
		{ "MSUB.S",  0x4602085Du, 1, 0 }, /* MSUB.S f1, f1, f2 */
		{ "MADDA.S", 0x4602081Eu, 1, 1 }, /* MADDA.S f1, f2 */
		{ "MSUBA.S", 0x4602081Fu, 1, 1 }, /* MSUBA.S f1, f2 */
		{ "ADD.S",   0x46020840u, 0, 0 }, /* ADD.S f1, f1, f2 */
		{ "SUB.S",   0x46020841u, 0, 0 }, /* SUB.S f1, f1, f2 */
		{ "ADDA.S",  0x46020818u, 0, 1 }, /* ADDA.S f1, f2 */
		{ "SUBA.S",  0x46020819u, 0, 1 }, /* SUBA.S f1, f2 */
		{ "RSQRT.S", 0x46020856u, 0, 0 }, /* RSQRT.S f1, f1, f2 */
		{ "MAX.S",   0x46020868u, 0, 0 }, /* MAX.S f1, f1, f2 */
		{ "MIN.S",   0x46020869u, 0, 0 }, /* MIN.S f1, f1, f2 */
		{ "C.EQ.S",  0x46020832u, 0, 0 }, /* C.EQ.S f1, f2 */
		{ "C.LT.S",  0x46020834u, 0, 0 }, /* C.LT.S f1, f2 */
		{ "C.LE.S",  0x46020836u, 0, 0 }, /* C.LE.S f1, f2 */
		{ "CVT.W.S", 0x46000864u, 0, 0 }, /* CVT.W.S f1, f1 */
		{ "CVT.S.W", 0x46800860u, 0, 0 }, /* CVT.S.W f1, f1 */
	};
	int fuzz = 6000;
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game, *game_started;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	unsigned i, k;
	int pass, n_rows = 0, n_fuzz = 0;

	if (argc < 3)
	{
		fprintf(stderr, "usage: eefpuexact <path-to-core> <scratch-dir>\n");
		return 1;
	}
	/* EEFPUEXACT_FUZZ: fewer random ops per op (an emulated arm64 run) */
	if (getenv("EEFPUEXACT_FUZZ"))
		fuzz = atoi(getenv("EEFPUEXACT_FUZZ"));
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "eefpuexact: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eefpuexact.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "eefpuexact: cannot write %s\n", path);
		return 1;
	}
	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eefpuexact: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "eefpuexact: core is missing an export\n");
		return 2;
	}
	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();

	/* pass 0: accurate option on; 1: soft float on */
	for (pass = 0; pass < 2; pass++)
	{
		int interp;
		s_ee_accurate = "enabled";
		s_soft        = pass ? "enabled" : "disabled";
		if (!load_game(NULL))
		{
			fprintf(stderr, "eefpuexact: retro_load_game failed\n");
			return 3;
		}
		if (game_started)
			game_started();

		for (interp = 0; interp < 2; interp++)
		{
			unsigned last_bad, misses;
			if (pass && interp)
				continue; /* the interpreter ran in pass 0 */
			misses = xp_rows(ee_prep, ee_exec, interp, &last_bad);
			n_rows++;
			if (misses)
			{
				printf("  FAIL %s%s: %u of the console rows differ, the last %s\n",
					interp ? "interpreter" : "recompiler", pass ? " (soft float)" : "", misses,
					last_bad < sizeof(s_rows) / sizeof(s_rows[0]) ? s_rows[last_bad].id : "?");
				s_failures++;
			}
		}

		if (!pass)
			for (k = 0; k < sizeof(ops) / sizeof(ops[0]); k++)
			{
				static unsigned triples[3 * 8000];
				unsigned rec, itp, n = (unsigned)fuzz;
				const unsigned fn = ops[k].word & 0x3Fu;
				const int divides = fn == 0x03u || fn == 0x16u; /* DIV.S, RSQRT.S */
				if (n > 8000)
					n = 8000;
				for (i = 0; i < n; i++)
				{
					unsigned a = xp_operand(), b = xp_operand();
					/* half the multiplies: operands whose product the
					 * tree corrects, often (low 16 bits of mantissas) */
					if (!divides && fn != 0x04u && (i & 1))
					{
						a = (a & ~0xFFFFu) | (xp_rand() & 0xFF00u);
						b = (b & ~0xFFFFu) | (xp_rand() & 0x00FFu);
					}
					/* A zero or denormal divisor (DIV.S, RSQRT.S): the interpreter gives
					 * the console's 0x7fffffff, the recompiler the
					 * largest host float, which it keeps on purpose (FPU.c
					 * checkDivideByZero). Not held here. */
					if (divides && !(b & 0x7F800000u))
						b |= 0x3F800000u;
					triples[3 * i] = a;
					triples[3 * i + 1] = b;
					triples[3 * i + 2] = xp_operand();
				}
				rec = xp_sweep(ee_prep, ee_exec, 0, ops[k].word, ops[k].acc_in, ops[k].acc_out, triples, n, NULL);
				itp = xp_sweep(ee_prep, ee_exec, 1, ops[k].word, ops[k].acc_in, ops[k].acc_out, triples, n, NULL);
				n_fuzz += (int)n;
				if (rec != itp)
				{
					printf("  FAIL %s: %u random operand sets, recompiler checksum %08x, interpreter %08x\n",
						ops[k].name, n, rec, itp);
					xp_first_miss(ee_prep, ee_exec, ops[k].word, ops[k].acc_in, ops[k].acc_out, triples, n);
					s_failures++;
				}
			}
		unload_game();
	}
	printf("eefpuexact: %d runs of the %u console rows, %d random ops, %d failures\n", n_rows, (unsigned)(sizeof(s_rows) / sizeof(s_rows[0])), n_fuzz, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
