/* vu0acc: VU0 macro-mode (COP2) multiply-accumulate chains from the
 * shipping recompiler and the interpreter, held to the console.
 *
 * The rows are imblackouthd-cloud's VU0ACC captures on a retail
 * SCPH-90001 Slim (libretro/parallel-ps2 issue #197): 12 runs of the
 * EE COP2 sequences below, each seeded with VMULAx.x ACC, vf5, vf8x, then
 *   kind 0: VMUL.xyz vf4,vf2,vf1; VADDw.x vf3,vf0,vf0w; VADDAy.x ACC,vf4,vf4y;
 *           VMADDz.x vf4,vf3,vf4z
 *   kind 1: VMUL.xyz vf7,vf6,vf4; VMULAx.x ACC,vf10,vf7x; VMADDAy.x ACC,vf10,vf7y;
 *           VMADDz.x vf2,vf10,vf7z (vf10.x = 1 from VADDw.x vf10,vf0,vf0w)
 *   kind 2: the same through vf8, vf5 and vf1
 *   kind 3: VMULz.x vf4,vf2,vf1z alone
 * Rows 0-7 are game operands (the elevator, warp and gurney chains);
 * 8-11 derived controls (an operand-order reversal and finite-max and
 * overflow seeds). Each row gives the three product words and the final
 * X; each F the MAC (high half) and STATUS (low) at the seed, the
 * product and the three stages after (kind 3: the product's, repeated).
 * The multiplier truncates and drops a bit the true product keeps, so
 * 1.0 x 0x44DC8000 is 0x44DC7FFF there, and the chains end an ulp or two
 * under the host's.
 *
 * The interpreter must give every row. So must the recompiler with the
 * VU exact multiply option on; with it off (the default, for speed) the
 * recompiler multiplies on the host and is not held to the rows.
 *
 * Usage: vu0acc <path-to-core> <scratch-dir> */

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
static const char* s_exact_mul = "enabled";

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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_vu0acc.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_mtvu"))               var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_ee_cpu"))             var->value = "Recompiler";
			else if (!strcmp(var->key, "pcsx2_vu_exact_mul"))       var->value = s_exact_mul;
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


#define LQC2(vf, off, base) ((0x36u << 26) | ((unsigned)(base) << 21) | ((unsigned)(vf) << 16) | ((unsigned)(off) & 0xffffu))
#define SQC2(vf, off, base) ((0x3Eu << 26) | ((unsigned)(base) << 21) | ((unsigned)(vf) << 16) | ((unsigned)(off) & 0xffffu))
#define LWC1(ft, off, base) ((0x31u << 26) | ((unsigned)(base) << 21) | ((unsigned)(ft) << 16) | ((unsigned)(off) & 0xffffu))
#define CFC2(rt, rd)  ((0x12u << 26) | (0x02u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define CTC2(rt, rd)  ((0x12u << 26) | (0x06u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(rd) << 11))
#define QMTC2(rt, vf) ((0x12u << 26) | (0x05u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(vf) << 11))
#define MTC1(rt, fs)  ((0x11u << 26) | (0x04u << 21) | ((unsigned)(rt) << 16) | ((unsigned)(fs) << 11))
#define VNOP          0x4A0002FFu
#define STATUS_CU012  0x70400000u /* CU0, CU1, CU2, BEV */
#define DATA          1792u       /* byte offset of the data block in the scratch page */

struct xp_case
{
	const char* name;
	int kind;
	unsigned in[8];  /* lhs x y z, rhs x y z, seed a, seed b */
	unsigned r[4];   /* product x y z, final x */
	unsigned f[5];   /* MAC << 16 | STATUS: seed, product, then three stages */
};

static const struct xp_case s_cases[] = {
	{ "elevator8", 0, { 0x41a80000u, 0xc1a80000u, 0x42280000u, 0xc2280000u, 0x00000000u, 0x42280000u, 0x00000000u, 0x3f800000u }, { 0xC45C8000u, 0x80000000u, 0x44DC8000u, 0x445C7FFEu }, { 0x00080041u, 0x00C400C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
	{ "elevator9", 0, { 0x41a80000u, 0x41a80000u, 0x42280000u, 0x00000000u, 0xc2280000u, 0x42280000u, 0x00000000u, 0x3f800000u }, { 0x00000000u, 0xC45C8000u, 0x44DC8000u, 0x445C7FFEu }, { 0x00080041u, 0x004800C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
	{ "elevator10", 0, { 0xc1a80000u, 0x41a80000u, 0x42280000u, 0x42280000u, 0x80000000u, 0x42280000u, 0x00000000u, 0x3f800000u }, { 0xC45C8000u, 0x80000000u, 0x44DC8000u, 0x445C7FFEu }, { 0x00080041u, 0x00C400C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
	{ "elevator11", 0, { 0xc1a80000u, 0xc1a80000u, 0x42280000u, 0x00000000u, 0x42280000u, 0x42280000u, 0x00000000u, 0x3f800000u }, { 0x80000000u, 0xC45C8000u, 0x44DC8000u, 0x445C7FFEu }, { 0x00080041u, 0x00C800C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
	{ "warp9", 0, { 0x43920000u, 0xc2540000u, 0x432e0000u, 0xc2140000u, 0x00000000u, 0x423c0000u, 0x00000000u, 0x3f800000u }, { 0xC628D000u, 0x80000000u, 0x45FF9000u, 0xC5242002u }, { 0x00080041u, 0x00C400C3u, 0x000000C0u, 0x008000C2u, 0x008000C2u } },
	{ "gurney3a", 1, { 0x00000000u, 0x80000000u, 0x00000000u, 0x80000000u, 0x43be0000u, 0x80000000u, 0x00000000u, 0x3f800000u }, { 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u }, { 0x00080041u, 0x00EE00C3u, 0x008800C3u, 0x008800C3u, 0x008800C3u } },
	{ "gurney3b", 2, { 0x00000000u, 0x80000000u, 0x00000000u, 0x00000000u, 0x43be0000u, 0x80000000u, 0x00000000u, 0x3f800000u }, { 0x00000000u, 0x80000000u, 0x80000000u, 0x00000000u }, { 0x00080041u, 0x006E00C3u, 0x000800C1u, 0x000800C1u, 0x000800C1u } },
	{ "gurney6", 2, { 0x80000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0xc5770000u, 0x00000000u, 0x3f800000u }, { 0x80000000u, 0x00000000u, 0x80000000u, 0x00000000u }, { 0x00080041u, 0x00AE00C3u, 0x008800C3u, 0x000800C1u, 0x000800C1u } },
	{ "direct", 3, { 0x3f800000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x44dc8000u, 0x00000000u, 0x3f800000u }, { 0x44DC7FFFu, 0x00000000u, 0x00000000u, 0x44DC7FFFu }, { 0x00080041u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u } },
	{ "reverse", 3, { 0x44dc8000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u }, { 0x44DC8000u, 0x00000000u, 0x00000000u, 0x44DC8000u }, { 0x00080041u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u } },
	{ "finite", 0, { 0x41a80000u, 0xc1a80000u, 0x42280000u, 0xc2280000u, 0x00000000u, 0x42280000u, 0x7fffffffu, 0x3f800000u }, { 0xC45C8000u, 0x80000000u, 0x44DC8000u, 0x445C7FFEu }, { 0x00000000u, 0x00C400C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
	{ "overflow", 0, { 0x41a80000u, 0xc1a80000u, 0x42280000u, 0xc2280000u, 0x00000000u, 0x42280000u, 0x7f800000u, 0x40000000u }, { 0xC45C8000u, 0x80000000u, 0x44DC8000u, 0x445C7FFEu }, { 0x80000208u, 0x00C400C3u, 0x000000C0u, 0x008000C2u, 0x000000C0u } },
};

static int s_failures;
static unsigned s_prog[512];
static unsigned s_np;
static int s_flag_reg;

static void xp_emit(unsigned w) { s_prog[s_np++] = w; }
static void xp_gap(void) { int i; for (i = 0; i < 8; i++) xp_emit(VNOP); }
/* MAC into the next FPR, STATUS into the one after */
static void xp_flags(void)
{
	xp_emit(CFC2(1, 17));
	xp_emit(CFC2(2, 16));
	xp_emit(MTC1(1, s_flag_reg));
	xp_emit(MTC1(2, s_flag_reg + 1));
	s_flag_reg += 2;
}

/* The case's EE program, with its operands after it at DATA, r8 the
 * scratch page's base: products and the final X are stored there and
 * read back into f0..f3, the flags go to f10..f19. */
static unsigned xp_build(const struct xp_case* k)
{
	const unsigned d = DATA / 4;
	s_np = 0;
	s_flag_reg = 10;
	memset(s_prog, 0, sizeof(s_prog));
	xp_emit(MTC0(10, 12));
	xp_emit(CTC2(0, 16)); xp_gap();
	xp_emit(LQC2(5, DATA + 32, 8)); xp_emit(LQC2(8, DATA + 48, 8)); xp_gap();
	xp_emit(0x4b0829bcu); xp_gap(); xp_flags();          /* VMULAx.x ACC, vf5, vf8x */
	xp_emit(CTC2(0, 16)); xp_gap();                        /* the seed's sticky bits, not ACC */
	xp_emit(LQC2(2, DATA + 0, 8)); xp_emit(LQC2(1, DATA + 16, 8)); xp_emit(QMTC2(0, 4)); xp_gap();
	if (k->kind == 0)
	{
		xp_emit(0x4bc1112au); xp_gap(); xp_emit(SQC2(4, DATA + 64, 8)); xp_flags();
		xp_emit(0x4b0000c3u); xp_gap(); xp_flags();
		xp_emit(0x4b04203du); xp_gap(); xp_flags();
		xp_emit(0x4b04190au); xp_gap(); xp_emit(SQC2(4, DATA + 80, 8)); xp_flags();
	}
	else if (k->kind == 3)
	{
		xp_emit(0x4b01111au); xp_gap(); xp_emit(SQC2(4, DATA + 64, 8)); xp_flags();
		s_flag_reg += 4;
		xp_emit(SQC2(4, DATA + 80, 8)); xp_flags();
	}
	else
	{
		const unsigned v_in = k->kind == 1 ? 4u : 5u, v_prod = k->kind == 1 ? 7u : 8u, v_dst = k->kind == 1 ? 2u : 1u;
		xp_emit(LQC2(6, DATA + 0, 8)); xp_emit(0x4b000283u); xp_emit(QMTC2(0, 1)); xp_emit(QMTC2(0, 2)); xp_gap();
		xp_emit(LQC2(v_in, DATA + 16, 8)); xp_gap();
		xp_emit(k->kind == 1 ? 0x4bc431eau : 0x4bc5322au); xp_gap(); xp_emit(SQC2(v_prod, DATA + 64, 8)); xp_flags();
		xp_emit(k->kind == 1 ? 0x4b0751bcu : 0x4b0851bcu); xp_gap(); xp_flags();
		xp_emit(k->kind == 1 ? 0x4b0750bdu : 0x4b0850bdu); xp_gap(); xp_flags();
		xp_emit(k->kind == 1 ? 0x4b07508au : 0x4b08504au); xp_gap(); xp_emit(SQC2(v_dst, DATA + 80, 8)); xp_flags();
	}
	xp_emit(LWC1(0, DATA + 64, 8)); xp_emit(LWC1(1, DATA + 68, 8));
	xp_emit(LWC1(2, DATA + 72, 8)); xp_emit(LWC1(3, DATA + 80, 8));
	xp_emit(0); xp_emit(0); xp_emit(0); xp_emit(0);
	s_prog[d + 0] = k->in[0]; s_prog[d + 1] = k->in[1]; s_prog[d + 2] = k->in[2];
	s_prog[d + 4] = k->in[3]; s_prog[d + 5] = k->in[4]; s_prog[d + 6] = k->in[5];
	s_prog[d + 8] = k->in[6];
	s_prog[d + 12] = k->in[7];
	return d + 24;
}

int main(int argc, char** argv)
{
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game, *game_started;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	ee_prep_t* ee_prep;
	ee_exec_t* ee_exec;
	unsigned c, i;
	int interp, runs = 0;

	if (argc < 3)
	{
		fprintf(stderr, "usage: vu0acc <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "vu0acc: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_vu0acc.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "vu0acc: cannot write %s\n", path);
		return 1;
	}
	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "vu0acc: cannot load %s\n", argv[1]);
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
		fprintf(stderr, "vu0acc: core is missing an export\n");
		return 2;
	}
	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();
	if (!load_game(NULL))
	{
		fprintf(stderr, "vu0acc: retro_load_game failed\n");
		return 3;
	}
	if (game_started)
		game_started();

	for (interp = 0; interp < 2; interp++)
		for (c = 0; c < sizeof(s_cases) / sizeof(s_cases[0]); c++)
		{
			const struct xp_case* k = &s_cases[c];
			unsigned char io[IO_SIZE];
			unsigned r[4], f[5];
			const unsigned words = xp_build(k);
			int bad = 0;
			memset(io, 0, sizeof(io));
			xp_put32(io + IO_GPR10, STATUS_CU012);
			xp_put32(io + IO_GPR8, 0x81000000u);       /* the scratch page, kseg0 */
			xp_put32(io + IO_GPR8 + 4, 0xFFFFFFFFu);
			ee_prep(s_prog, words);
			ee_exec(interp, io, s_np);
			for (i = 0; i < 4; i++)
				r[i] = xp_get32(io + IO_FPR(i));
			for (i = 0; i < 5; i++)
				f[i] = (xp_get32(io + IO_FPR(10 + 2 * i)) << 16) | (xp_get32(io + IO_FPR(11 + 2 * i)) & 0xffffu);
			for (i = 0; i < 4; i++)
				bad |= r[i] != k->r[i];
			for (i = 0; i < 5; i++)
				bad |= f[i] != k->f[i];
			runs++;
			if (bad)
			{
				printf("  FAIL %s (%s): R %08x %08x %08x %08x F %08x %08x %08x %08x %08x\n",
					k->name, interp ? "interpreter" : "recompiler", r[0], r[1], r[2], r[3], f[0], f[1], f[2], f[3], f[4]);
				printf("       console:  R %08x %08x %08x %08x F %08x %08x %08x %08x %08x\n",
					k->r[0], k->r[1], k->r[2], k->r[3], k->f[0], k->f[1], k->f[2], k->f[3], k->f[4]);
				s_failures++;
			}
		}
	unload_game();
	printf("vu0acc: %d runs, %d failures\n", runs, s_failures);
	fflush(stdout);
	deinit_fn();
	return s_failures ? 1 : 0;
}
