/* eefpusqrt: SQRT.S and RSQRT.S, from the shipping EE recompiler and the
 * interpreter, at zero and negative operands.
 *
 * A negative root raises I, -0 included; a zero divisor then adds I for
 * 0/0 or D for x/0, so RSQRT.S of x by -0 is I and D both, and the
 * result takes Fs's sign. SQRT.S of -0 is +0, with I (PCSX2/pcsx2
 * 6d05c7e; the console gives +0 and signs RSQRT.S's saturated result by
 * Fs, ps2autotests ee_fpu/sqrt). The interpreter left -0's I out of
 * RSQRT.S; the arm64 recompiler signed by Ft, set D for 0/0 and returned
 * -0 for SQRT.S of -0 without I.
 *
 * Each program sets Status.CU1, then runs RSQRT.S f2, f0, f1 and
 * SQRT.S f3, f1; FCR31's D, I, SD and SI are read after each op, through
 * the recompiler and the interpreter, with the EE accurate FPU option on
 * (iFPUd.c) and off (iFPU.c). The flags must match each other and
 * the rule above, and the results their sign and zero rules.
 *
 * Usage: eefpusqrt <path-to-core> <scratch-dir> */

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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_eefpusqrt.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))               var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))             var->value = "Recompiler";
			else if (!strcmp(var->key, "pcsx2_ee_accurate_fpu"))    var->value = s_ee_accurate;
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

static int s_failures;
static int s_cases;

/* fs, ft; the results; FCR31 after RSQRT.S (r9) and after SQRT.S */
static void run(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned fs, unsigned ft,
	unsigned* rsqrt, unsigned* sqrt, unsigned* rflags, unsigned* sflags)
{
	static const unsigned prog[] = {
		MTC0(10, 12), /* Status: COP1 usable */
		RSQRTS(2, 0, 1),
		CFC1(9, 31),
		SQRTS(3, 1),
		0, 0, 0, 0, 0
	};
	unsigned char io[IO_SIZE];
	memset(io, 0, sizeof(io));
	xp_put32(io + IO_FPR(0), fs);
	xp_put32(io + IO_FPR(1), ft);
	xp_put32(io + IO_FPR(2), 0x12345678u);
	xp_put32(io + IO_FPR(3), 0x12345678u);
	xp_put32(io + IO_GPR10, STATUS_CU01);
	ee_prep(prog, sizeof(prog) / sizeof(prog[0]));
	ee_exec(interp, io, 4);
	*rsqrt  = xp_get32(io + IO_FPR(2));
	*sqrt   = xp_get32(io + IO_FPR(3));
	*rflags = xp_get32(io + IO_GPR9) & FLAGS;
	/* (I and D only: the sticky bits keep what RSQRT.S set) */
	*sflags = xp_get32(io + IO_FCR31) & 0x30000u;
}

static void fail(const char* who, unsigned fs, unsigned ft, const char* what, unsigned got, unsigned want)
{
	printf("  FAIL %s rsqrt %08x / %08x: %s %08x, want %08x\n", who, fs, ft, what, got, want);
	s_failures++;
}

int main(int argc, char** argv)
{
	static const unsigned vals[] = { 0x00000000, 0x80000000, 0x00000001, 0x80400000, 0x3f800000, 0xbf800000, 0x41c80000, 0xc1c80000, 0x7f7fffff, 0xff7fffff };
	const unsigned nv = sizeof(vals) / sizeof(vals[0]);
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	retro_simple_t* game_started;
	unsigned i, j;
	int interp, acc;

	if (argc < 3)
	{
		fprintf(stderr, "usage: eefpusqrt <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "eefpusqrt: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eefpusqrt.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "eefpusqrt: cannot write %s\n", path);
		return 1;
	}

	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eefpusqrt: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "eefpusqrt: core is missing an export\n");
		return 2;
	}

	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();
	for (acc = 0; acc < 2; acc++)
	{
		s_ee_accurate = acc ? "disabled" : "enabled";
		if (!load_game(NULL))
		{
			fprintf(stderr, "eefpusqrt: retro_load_game failed\n");
			return 3;
		}
		/* the arm64 EE runs its JIT only past a game's entry point */
		if (game_started)
			game_started();

		for (i = 0; i < nv; i++)
		for (j = 0; j < nv; j++)
		{
			const unsigned fs = vals[i], ft = vals[j];
			const int fs_zero = !(fs & 0x7f800000u), ft_zero = !(ft & 0x7f800000u);
			unsigned want_r = (ft & 0x80000000u) ? FI : 0;
			const unsigned want_s = (ft & 0x80000000u) ? 0x20000u : 0;
			unsigned r[2], q[2], rf[2], sf[2];
			const char* who[2] = { "recompiler", "interpreter" };
			if (ft_zero)
				want_r |= fs_zero ? FI : FD;
			for (interp = 0; interp < 2; interp++)
				run(ee_prep, ee_exec, interp, fs, ft, &r[interp], &q[interp], &rf[interp], &sf[interp]);
			s_cases++;
			for (interp = 0; interp < 2; interp++)
			{
				if (rf[interp] != want_r)
					fail(who[interp], fs, ft, "RSQRT.S flags", rf[interp], want_r);
				if (sf[interp] != want_s)
					fail(who[interp], fs, ft, "SQRT.S flags (of ft)", sf[interp], want_s);
				if (ft_zero && (r[interp] & 0x80000000u) != (fs & 0x80000000u))
					fail(who[interp], fs, ft, "RSQRT.S by zero, sign", r[interp], fs & 0x80000000u);
				if (ft_zero && q[interp] != 0)
					fail(who[interp], fs, ft, "SQRT.S of zero", q[interp], 0);
			}
		}
		unload_game();
	}
	printf("eefpusqrt: %d operand pairs, %d failures\n", s_cases, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
