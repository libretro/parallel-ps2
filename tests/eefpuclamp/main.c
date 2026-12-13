/* eefpuclamp: the EE FPU arithmetic ops from the shipping recompiler, in
 * every FPU clamp mode, must leave alone every FPU register they do not
 * write.
 *
 * In the extra clamp mode recMADDtemp clamped EEREC_ACC on the paths
 * where ACC is not in a register. EEREC_ACC then decodes as 0, so the
 * clamp hit xmm0 and whatever guest register the block had put there:
 * a NaN parked in it came back as fMax (PCSX2 issue 15254).
 *
 * Each program parks a bystander holding 0x7f801234 in a register early
 * in the block, so the allocator gives it xmm0, optionally caches the
 * op's sources, runs the op, then copies the bystander to f15 so a
 * clobbered cache copy is seen even where the register is not written
 * back. Every register outside the op's result and f15 must come back as
 * seeded, and f15 as the bystander. The interpreter runs the same
 * programs as a check on the harness, and the op's result must change
 * from its seed, so a program that never ran cannot pass.
 *
 * A second pass seeds the op's own sources and ACC with that value and
 * caches the sources dirty first: the extra clamp mode clamps what an op
 * reads, but only in a copy. The guest registers it reads keep their
 * bits, as the interpreter and the console keep them.
 *
 * The grid runs with the EE accurate FPU option on (the double-precision
 * emitter, iFPUd.c) and off (iFPU.c, the one the clamp modes shape).
 * The programs set Status.CU1 first: the synthetic boot leaves COP1
 * unusable, and every FPU op would raise an exception instead.
 *
 * Usage: eefpuclamp <path-to-core> <scratch-dir> */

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
typedef void ee_clamp_t(int);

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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_eefpuclamp.bin";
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

#define CANARY 0x7f801234u
#define COP1S(funct, ft, fs, fd) ((0x11u << 26) | (0x10u << 21) | ((unsigned)(ft) << 16) | \
	((unsigned)(fs) << 11) | ((unsigned)(fd) << 6) | (funct))
#define MOVS(fd, fs)  COP1S(0x06u, 0, fs, fd)
#define MTC1(rt, fs)  ((0x11u << 26) | (0x04u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(fs) << 11))
#define IO_FPR(i)     ((i) * 4)
#define IO_ACC        128
#define IO_FCR31      132
#define IO_ACCFLAG    136
#define IO_GPR8       140
#define IO_GPR9       148
#define MTC0(rt, rd)  ((0x10u << 26) | (0x04u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define STATUS_CU01   0x30400000u /* CU0, CU1, BEV: the synthetic boot leaves COP1 unusable */
#define IO_SIZE       172

static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* funct, writes ACC rather than fd, result can equal a source (so an
 * fd aliasing a source may legitimately come back unchanged) */
static const unsigned s_ops[][3] = {
	{0x00u, 0, 0}, /* add.s   */
	{0x01u, 0, 0}, /* sub.s   */
	{0x02u, 0, 0}, /* mul.s   */
	{0x03u, 0, 0}, /* div.s   */
	{0x16u, 0, 0}, /* rsqrt.s */
	{0x18u, 1, 0}, /* adda.s  */
	{0x19u, 1, 0}, /* suba.s  */
	{0x1Au, 1, 0}, /* mula.s  */
	{0x1Cu, 0, 0}, /* madd.s  */
	{0x1Du, 0, 0}, /* msub.s  */
	{0x1Eu, 1, 0}, /* madda.s */
	{0x1Fu, 1, 0}, /* msuba.s */
	{0x28u, 0, 1}, /* max.s   */
	{0x29u, 0, 1}, /* min.s   */
};
static const char* const s_op_names[] = {"add.s", "sub.s", "mul.s", "div.s", "rsqrt.s", "adda.s", "suba.s",
	"mula.s", "madd.s", "msub.s", "madda.s", "msuba.s", "max.s", "min.s"};

/* EEFPUCLAMP_DUMP=<file>: one line per program with the op's result
 * and ACC, so two cores can be diffed for bit-identical output (the
 * checks above only see that a result changed, not its value). */
static FILE* s_dump;

/* fd, fs, ft: distinct, and each of the destination-equals-source and
 * shared-source forms the emitter treats separately */
static const unsigned s_shapes[][3] = {
	{1, 2, 3}, {2, 2, 3}, {3, 2, 3}, {1, 2, 2}, {2, 2, 2},
};

static int s_failures;
static int s_cases;

static int s_raw_src;

static void xp_fail(const char* what, int clamp, int interp, unsigned op, unsigned park,
	unsigned cache, const unsigned* shape, int reg, unsigned got, unsigned want)
{
	if (++s_failures <= 20)
		printf("  FAIL %s: accurate=%s %s clamp=%d %s park=%u cache=%u fd=%u fs=%u ft=%u: "
			"%s%d = %08x, want %08x%s\n", what, s_ee_accurate, s_op_names[op], clamp,
			interp ? "interp" : "rec", park, cache, shape[0], shape[1], shape[2],
			reg < 0 ? "acc" : "f", reg < 0 ? 0 : reg, got, want,
			s_raw_src ? " (raw sources)" : "");
}

static void xp_case(ee_prep_t* ee_prep, ee_exec_t* ee_exec, int clamp, int interp,
	unsigned op, unsigned park, unsigned cache, const unsigned* shape)
{
	static unsigned char io[IO_SIZE];
	unsigned prog[13];
	unsigned n = 0, i, seed[32], acc_seed = 0x3F800000u;
	const unsigned fd = shape[0], fs = shape[1], ft = shape[2];
	const int writes_acc = (int)s_ops[op][1];

	/* bystanders hold the canary; the op's operands ordinary values, or
	 * the canary too in the raw-sources pass */
	for (i = 0; i < 32; i++)
		seed[i] = CANARY;
	seed[fs] = s_raw_src ? CANARY : 0x40000000u; /* 2.0 */
	seed[ft] = (ft == fs) ? seed[fs] : (s_raw_src ? CANARY : 0x40400000u); /* 3.0 */
	if (s_raw_src)
		acc_seed = CANARY;
	if (!writes_acc && fd != fs && fd != ft)
		seed[fd] = 0x41200000u; /* 10.0 */

	prog[n++] = MTC0(9, 12);
	/* park a dirty bystander first, so it is the block's first XMM */
	if (park == 0)
		prog[n++] = MTC1(8, 12);
	else if (park == 1)
		prog[n++] = MOVS(12, 12);
	else
		prog[n++] = MOVS(12, 14);
	if (cache & 1)
		prog[n++] = MOVS(fs, fs);
	if ((cache & 2) && ft != fs)
		prog[n++] = MOVS(ft, ft);
	prog[n++] = COP1S(s_ops[op][0], ft, fs, writes_acc ? 0 : fd);
	prog[n++] = MOVS(15, 12);
	prog[n++] = 0x1000FFFFu; /* b . */
	prog[n++] = 0;

	memset(io, 0, sizeof(io));
	for (i = 0; i < 32; i++)
		xp_put32(io + IO_FPR(i), seed[i]);
	xp_put32(io + IO_ACC, acc_seed);
	xp_put32(io + IO_GPR8, CANARY);
	xp_put32(io + IO_GPR9, STATUS_CU01);

	ee_prep(prog, n);
	ee_exec(interp, io, n);
	s_cases++;

	for (i = 0; i < 32; i++)
	{
		const unsigned got = xp_get32(io + IO_FPR(i));
		if (!writes_acc && i == fd)
		{
			if (!s_raw_src && got == seed[i]
				&& !(s_ops[op][2] && (fd == fs || fd == ft)))
				xp_fail("result unchanged", clamp, interp, op, park, cache, shape, (int)i, got, seed[i]);
			continue;
		}
		if (got != seed[i])
			xp_fail("bystander changed", clamp, interp, op, park, cache, shape, (int)i, got, seed[i]);
	}
	if (writes_acc)
	{
		if (!s_raw_src && xp_get32(io + IO_ACC) == acc_seed)
			xp_fail("result unchanged", clamp, interp, op, park, cache, shape, -1, acc_seed, acc_seed);
	}
	else if (xp_get32(io + IO_ACC) != acc_seed)
		xp_fail("acc changed", clamp, interp, op, park, cache, shape, -1, xp_get32(io + IO_ACC), acc_seed);

	if (s_dump)
		fprintf(s_dump, "%s clamp=%d raw=%d %s %s park=%u cache=%u fd=%u fs=%u ft=%u: fd=%08x acc=%08x fcr31=%08x\n",
			s_ee_accurate, clamp, s_raw_src, interp ? "interp" : "rec", s_op_names[op], park, cache,
			fd, fs, ft, xp_get32(io + IO_FPR(fd)), xp_get32(io + IO_ACC), xp_get32(io + IO_FCR31));
}

int main(int argc, char** argv)
{
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	ee_clamp_t* ee_clamp;
	retro_simple_t* game_started;
	int acc, clamp, interp;
	unsigned op, park, cache, shape;

	if (argc < 3)
	{
		fprintf(stderr, "usage: eefpuclamp <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif

	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "eefpuclamp: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	if (getenv("EEFPUCLAMP_DUMP"))
		s_dump = fopen(getenv("EEFPUCLAMP_DUMP"), "w");
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_eefpuclamp.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "eefpuclamp: cannot write %s\n", path);
		return 1;
	}

	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "eefpuclamp: cannot load %s\n", argv[1]);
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
	ee_clamp        = (ee_clamp_t*)xp_sym(h, "ps2_audit_ee_clamp");
	game_started    = (retro_simple_t*)xp_sym(h, "ps2_audit_ee_game_started");
	if (!set_environment || !init_fn || !deinit_fn || !unload_game || !load_game ||
		!set_video || !ee_prep || !ee_exec || !ee_clamp)
	{
		fprintf(stderr, "eefpuclamp: core is missing an export\n");
		return 2;
	}

	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();

	for (acc = 0; acc < 2; acc++)
	{
		/* the double-precision path, and the single-precision one the
		 * clamp modes shape */
		s_ee_accurate = acc ? "disabled" : "enabled";
		if (!load_game(NULL))
		{
			fprintf(stderr, "eefpuclamp: retro_load_game failed\n");
			return 3;
		}
		/* the arm64 EE runs its JIT only past a game's entry point */
		if (game_started)
			game_started();
		for (clamp = 0; clamp <= 3; clamp++)
		{
			ee_clamp(clamp);
			for (s_raw_src = 0; s_raw_src < 2; s_raw_src++)
			for (interp = 0; interp < 2; interp++)
				for (op = 0; op < sizeof(s_ops) / sizeof(s_ops[0]); op++)
					for (park = 0; park < 3; park++)
						for (cache = 0; cache < 4; cache++)
							for (shape = 0; shape < sizeof(s_shapes) / sizeof(s_shapes[0]); shape++)
								xp_case(ee_prep, ee_exec, clamp, interp, op, park, cache, s_shapes[shape]);
		}
		ee_clamp(1);
		unload_game();
	}
	printf("eefpuclamp: %d programs, %d failures\n", s_cases, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
