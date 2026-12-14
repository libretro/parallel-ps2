/* eefbrst: CTC2 to FBRST and to STATUS from the shipping EE recompiler
 * leave them as the interpreter does.
 *
 * FBRST keeps the written value's DE and TE bits (0x0C0C), and a reset
 * bit (0x002 VU0, 0x200 VU1) then stops that VU, clearing its half of
 * FBRST: VU0.c writes, then resets. The x86 recompiler reset first and
 * wrote after, so a write that reset a VU left that VU's DE/TE bits set
 * (PCSX2/pcsx2 d20a95c).
 *
 * A CTC2 to STATUS writes the sticky flags only (0xFC0) and keeps the
 * current flags (0x3F). The recompilers did; the interpreter wrote the
 * whole value (PCSX2/pcsx2 3f682f6).
 *
 * Each program sets Status.CU2 (the synthetic boot leaves COP2
 * unusable), writes FBRST from r8 with CTC2 and reads it back into r9
 * with CFC2, through the recompiler and through the interpreter; r9
 * must be the interpreter's value, which the harness also checks
 * against the rule above.
 *
 * Usage: eefbrst <path-to-core> <scratch-dir> */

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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_eefbrst.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))               var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))             var->value = "Recompiler";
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
#define CTC2(rt, rd)  ((0x12u << 26) | (0x06u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define CFC2(rt, rd)  ((0x12u << 26) | (0x02u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define REG_FBRST     28
#define REG_STATUS    16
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
static int s_cases;

/* FBRST after the write: DE/TE kept, a reset clearing its VU's half */
static unsigned want_fbrst(unsigned v)
{
	unsigned r = v & 0x0C0Cu;
	if (v & 0x002u)
		r &= ~0xffu;
	if (v & 0x200u)
		r &= ~0xff00u;
	return r;
}

static unsigned run(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int interp, unsigned reg, unsigned value)
{
	const unsigned prog[] = {
		MTC0(10, 12), /* Status: COP2 usable */
		CTC2(8, reg),
		CFC2(9, reg),
		0, 0, 0, 0, 0
	};
	unsigned char io[IO_SIZE];
	memset(io, 0, sizeof(io));
	xp_put32(io + IO_GPR8, value);
	xp_put32(io + IO_GPR9, 0xdeadbeefu);
	xp_put32(io + IO_GPR10, STATUS_CU012);
	ee_prep(prog, sizeof(prog) / sizeof(prog[0]));
	ee_exec(interp, io, 3);
	return xp_get32(io + IO_GPR9);
}

int main(int argc, char** argv)
{
	static const unsigned values[] = { 0x0000, 0x000C, 0x000E, 0x0002, 0x0C00, 0x0E00, 0x0200, 0x0C0C, 0x0E0E, 0x0E0C, 0x0C0E, 0xFFFF };
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	retro_simple_t* game_started;
	unsigned i, before;

	if (argc < 3)
	{
		fprintf(stderr, "usage: eefbrst <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "eefbrst: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eefbrst.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "eefbrst: cannot write %s\n", path);
		return 1;
	}

	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eefbrst: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "eefbrst: core is missing an export\n");
		return 2;
	}

	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();
	if (!load_game(NULL))
	{
		fprintf(stderr, "eefbrst: retro_load_game failed\n");
		return 3;
	}
	/* the arm64 EE runs its JIT only past a game's entry point */
	if (game_started)
		game_started();

	for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
	{
		const unsigned want = want_fbrst(values[i]);
		const unsigned by_interp = run(ee_prep, ee_exec, 1, REG_FBRST, values[i]);
		const unsigned by_rec = run(ee_prep, ee_exec, 0, REG_FBRST, values[i]);
		s_cases++;
		if (by_interp != want)
		{
			printf("  FAIL harness: interpreter FBRST %04x after writing %04x, want %04x\n", by_interp, values[i], want);
			s_failures++;
		}
		if (by_rec != by_interp)
		{
			printf("  FAIL recompiler FBRST %04x after writing %04x, the interpreter %04x\n", by_rec, values[i], by_interp);
			s_failures++;
		}
	}

	/* STATUS: the current flags as they were, the sticky ones written.
	 * First clear the current flags through a write of zero sticky
	 * flags, so the expected value is known whatever the boot left. */
	run(ee_prep, ee_exec, 1, REG_STATUS, 0);
	before = run(ee_prep, ee_exec, 1, REG_STATUS, 0) & 0x3Fu;
	for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
	{
		const unsigned want = before | (values[i] & 0xFC0u);
		const unsigned by_interp = run(ee_prep, ee_exec, 1, REG_STATUS, values[i]);
		const unsigned by_rec = run(ee_prep, ee_exec, 0, REG_STATUS, values[i]);
		s_cases++;
		if (by_interp != want)
		{
			printf("  FAIL interpreter STATUS %04x after writing %04x, want %04x\n", by_interp, values[i], want);
			s_failures++;
		}
		if (by_rec != want)
		{
			printf("  FAIL recompiler STATUS %04x after writing %04x, want %04x\n", by_rec, values[i], want);
			s_failures++;
		}
	}

	unload_game();
	printf("eefbrst: %d writes, %d failures\n", s_cases, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
