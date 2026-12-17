/* eefpuexact: EE FPU MUL.S, DIV.S and SQRT.S from the shipping
 * recompiler, held to the console and to the interpreter.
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
 * the accurate option on must match the interpreter bit for bit (a DIV.S
 * by zero aside, whose result the recompiler keeps a host float).
 *
 * Usage: eefpuexact <path-to-core> <scratch-dir> */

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
#define COP1S(funct, ft, fs, fd) ((0x11u << 26) | (0x10u << 21) | ((unsigned)(ft) << 16) | \
	((unsigned)(fs) << 11) | ((unsigned)(fd) << 6) | (funct))
#define CFC1(rt, fs)  ((0x11u << 26) | (0x02u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(fs) << 11))
#define RSQRTS(fd, fs, ft) COP1S(0x16u, ft, fs, fd)
#define SQRTS(fd, ft)      COP1S(0x04u, ft, 0, fd)
#define STATUS_CU01   0x30400000u /* CU0, CU1, BEV */
#define IO_FPR(i)     ((i) * 4)
#define IO_FCR31      132
#define IO_GPR8       140
#define IO_GPR9       148
#define IO_GPR10      156
#define IO_SIZE       172
#define FLAGS         0x30060u /* I, D, SI, SD */
#define FI            0x20040u /* I, SI */
#define FD            0x10020u /* D, SD */

static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}


#define CTC1(rt, fs)  ((0x11u << 26) | (0x06u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(fs) << 11))
#define FLAGMASK      0x0083F078u /* C, I, D, O, U, SI, SD, SO, SU */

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
};

static int s_failures;

/* One op: FCR31 set from gpr8, the op, FCR31 into gpr9 */
static void xp_run(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned word,
	unsigned fs_val, unsigned ft_val, unsigned fcr, unsigned* result, unsigned* fcr_out)
{
	const unsigned ft = (word >> 16) & 31, fs = (word >> 11) & 31, fd = (word >> 6) & 31;
	unsigned prog[9];
	unsigned char io[IO_SIZE];
	memset(io, 0, sizeof(io));
	prog[0] = MTC0(10, 12);
	prog[1] = CTC1(8, 31);
	prog[2] = word;
	prog[3] = CFC1(9, 31);
	prog[4] = prog[5] = prog[6] = prog[7] = prog[8] = 0;
	xp_put32(io + IO_FPR(fs), fs_val);
	xp_put32(io + IO_FPR(ft), ft_val);
	if (fd != fs && fd != ft)
		xp_put32(io + IO_FPR(fd), 0x12345678u);
	xp_put32(io + IO_GPR10, STATUS_CU01);
	xp_put32(io + IO_GPR8, fcr);
	ee_prep(prog, 9);
	ee_exec(interp, io, 4);
	*result  = xp_get32(io + IO_FPR(fd));
	*fcr_out = xp_get32(io + IO_GPR9);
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
	static const struct { const char* name; unsigned word; } ops[] = {
		{ "MUL.S",  0x46020842u }, /* MUL.S f1, f1, f2 */
		{ "DIV.S",  0x46020843u }, /* DIV.S f1, f1, f2 */
		{ "SQRT.S", 0x46020844u }, /* SQRT.S f1, f2 */
	};
	const int fuzz = 6000;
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
		s_ee_accurate = "enabled";
		s_soft        = pass ? "enabled" : "disabled";
		if (!load_game(NULL))
		{
			fprintf(stderr, "eefpuexact: retro_load_game failed\n");
			return 3;
		}
		if (game_started)
			game_started();

		for (i = 0; i < sizeof(s_rows) / sizeof(s_rows[0]); i++)
		{
			const struct xp_row* r = &s_rows[i];
			int interp;
			for (interp = 0; interp < 2; interp++)
			{
				unsigned got, fcr;
				if (pass && interp)
					continue; /* the interpreter ran in pass 0 */
				xp_run(ee_prep, ee_exec, interp, r->word, r->fs, r->ft, r->before, &got, &fcr);
				n_rows++;
				if (got != r->result || (fcr & FLAGMASK) != (r->after & FLAGMASK))
				{
					printf("  FAIL %s, %s%s: %08x, %08x -> %08x FCR31 %08x; console %08x FCR31 %08x\n",
						r->id, interp ? "interpreter" : "recompiler", pass ? " (soft float)" : "",
						r->fs, r->ft, got, fcr, r->result, r->after);
					s_failures++;
				}
			}
		}

		if (!pass)
			for (k = 0; k < sizeof(ops) / sizeof(ops[0]); k++)
				for (i = 0; i < (unsigned)fuzz; i++)
				{
					unsigned a = xp_operand(), b = xp_operand();
					unsigned rr, rf, ir, iff;
					/* half the multiplies: operands whose product the
					 * tree corrects, often (low 16 bits of mantissas) */
					if (k == 0 && (i & 1))
					{
						a = (a & ~0xFFFFu) | (xp_rand() & 0xFF00u);
						b = (b & ~0xFFFFu) | (xp_rand() & 0x00FFu);
					}
					xp_run(ee_prep, ee_exec, 0, ops[k].word, a, b, 0, &rr, &rf);
					xp_run(ee_prep, ee_exec, 1, ops[k].word, a, b, 0, &ir, &iff);
					n_fuzz++;
					/* A zero or denormal divisor: the interpreter gives the
					 * console's 0x7fffffff, the recompiler the largest host
					 * float, which it keeps on purpose (FPU.c checkDivide-
					 * ByZero); only the flags are held there. */
					if (k == 1 && !(b & 0x7F800000u))
						rr = ir;
					if (rr != ir || (rf & FLAGMASK) != (iff & FLAGMASK))
					{
						if (s_failures < 40)
							printf("  FAIL %s %08x, %08x: recompiler %08x FCR31 %08x, interpreter %08x FCR31 %08x\n",
								ops[k].name, a, b, rr, rf, ir, iff);
						s_failures++;
					}
				}
		unload_game();
	}
	printf("eefpuexact: %d console row runs, %d random ops, %d failures\n", n_rows, n_fuzz, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
