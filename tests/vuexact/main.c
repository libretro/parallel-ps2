/* vuexact: with VU accurate add/sub and exact multiply on, the VU
 * recompilers claim the interpreter's arithmetic for every upper op: the
 * same result bits. (With exact multiply off a product may differ from
 * the PS2's by an ulp; that is what the option is for.) Each program runs
 * on the recompiler and on the interpreter, and the whole VF and ACC
 * state after it must agree.
 *
 * Two passes draw finite operands with moderate exponents, including
 * mantissas whose products carry into a second integer bit: the arm64
 * exact multiplier once dropped that carry's normalising shift (a64_neg
 * encoded a GPR SUB for a vector operand), so those products came back
 * with the mantissa doubled. The edge pass draws exponent 255 and the top
 * and bottom few as well: arm64 once sent exponent-255 operands and
 * saturating sums through the host adder, and the fused-overflow
 * saturation of x86 single-lane MADDA/MSUBA landed on ACC's other lanes.
 * The div pass runs DIV, SQRT and RSQRT, and the EFU square roots and
 * reciprocal, with exact divide on. The div rows run DIV, SQRT and RSQRT
 * with it off, in VU0 and VU1 micro mode and in COP2, and ESQRT, ERSQRT
 * and ERCPR in VU1, on four console rows and 36 of the model's where its
 * last digit is the likelier one, which the recompilers' own last-digit
 * rules (mVUdivRound, mVUsqrtRound) get right. OPMULA and OPMSUB are defined for
 * .xyz only and run with that mask.
 *
 * Usage: vuexact <path-to-core> <scratch-dir> [micro]
 *   micro: VU0/VU1 micro mode only. */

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
typedef void vu_prep_t(int, int, const unsigned char*, unsigned);
typedef void vu_exec_t(int, int, unsigned char*, unsigned);
typedef void ee_prep_t(const unsigned*, unsigned);
typedef void ee_exec_t(int, unsigned char*, unsigned);
typedef void vu_clamp_t(int, int);
typedef void vu_regs_t(int, int, unsigned char*);

static char s_system_dir[1024];
static const char* s_exact_mul  = "disabled";
static const char* s_acc_addsub = "disabled";
static const char* s_exact_div = "disabled";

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
	if (level < RETRO_LOG_ERROR)
		return;
	va_start(ap, fmt);
	printf("  [core] ");
	vprintf(fmt, ap);
	va_end(ap);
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
			if      (!strcmp(var->key, "pcsx2_bios"))               var->value = "lrps2_vuexact.bin";
			else if (!strcmp(var->key, "pcsx2_renderer"))           var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_vu_exact_mul"))       var->value = s_exact_mul;
			else if (!strcmp(var->key, "pcsx2_vu_accurate_addsub")) var->value = s_acc_addsub;
			else if (!strcmp(var->key, "pcsx2_vu_exact_div"))       var->value = s_exact_div;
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
static unsigned xp_get32(const unsigned char* p)
{
	return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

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
	if (fwrite(rom, 1, sizeof(rom), f) != sizeof(rom)) { fclose(f); return 0; }
	return fclose(f) == 0;
}

/* ---- encodings ---- */
#define LNOP   0x8000033Cu
#define UNOP   0x000002FFu
#define EBIT   (1u << 30)
#define LOWER(code, dest, ft, fs) ((0x40u << 25) | ((unsigned)(dest) << 21) | ((unsigned)(ft) << 16) | ((unsigned)(fs) << 11) | (code))
#define C_MOVE  0x33Cu
#define C_MR32  0x33Du
#define C_DIV   0x3BCu
#define C_SQRT  0x3BDu
#define C_RSQRT 0x3BEu
#define C_WAITQ 0x3BFu
#define C_WAITP 0x7BFu
#define C_MFIR  0x3FDu
#define C_MFP   0x67Cu
#define MOVE(dest, ft, fs) LOWER(C_MOVE, dest, ft, fs)
#define COP2CO(w) ((0x12u << 26) | (1u << 25) | (w))

/* regs_io (micro exec): VF 512 | VI 128 | ACC 16 | Q 4 | P 4 */
#define IO_VF(r, l) ((r) * 16 + (l) * 4)
#define IO_VI(i)    (512 + (i) * 4)
#define IO_ACC(l)   (640 + (l) * 4)
#define IO_Q        656
#define IO_P        660
#define IO_SIZE     664
/* ps2_audit_vu_regs layout: VF 512 | ACC 16 | Q 4 | P 4 | I 4 */
#define RG_SIZE 540

/* written target kinds */
enum { W_NONE, W_FD, W_FT, W_ACC, W_Q, W_P };

typedef struct
{
	const char* name;
	int lower;       /* lower-slot op */
	unsigned word;   /* encoding with reg fields zero */
	int wkind;
	int reads_acc;
	int efu;         /* VU1 micro only */
	int macro_ok;
} op_t;

static op_t s_ops[160];
static int s_nops;

static const char* const s_prim_names[48] = {
	"ADDx","ADDy","ADDz","ADDw","SUBx","SUBy","SUBz","SUBw",
	"MADDx","MADDy","MADDz","MADDw","MSUBx","MSUBy","MSUBz","MSUBw",
	"MAXx","MAXy","MAXz","MAXw","MINIx","MINIy","MINIz","MINIw",
	"MULx","MULy","MULz","MULw","MULq","MAXi","MULi","MINIi",
	"ADDq","MADDq","ADDi","MADDi","SUBq","MSUBq","SUBi","MSUBi",
	"ADD","MADD","MUL","MAX","SUB","MSUB","OPMSUB","MINI"};
static const char* const s_spec_names[4][12] = {
	{"ADDAx","SUBAx","MADDAx","MSUBAx","ITOF0","FTOI0","MULAx","MULAq","ADDAq","SUBAq","ADDA","SUBA"},
	{"ADDAy","SUBAy","MADDAy","MSUBAy","ITOF4","FTOI4","MULAy","ABS","MADDAq","MSUBAq","MADDA","MSUBA"},
	{"ADDAz","SUBAz","MADDAz","MSUBAz","ITOF12","FTOI12","MULAz","MULAi","ADDAi","SUBAi","MULA","OPMULA"},
	{"ADDAw","SUBAw","MADDAw","MSUBAw","ITOF15","FTOI15","MULAw","CLIP","MADDAi","MSUBAi",NULL,"NOP"}};

static void xp_add(const char* name, int lower, unsigned word, int wkind, int racc, int efu, int macro_ok)
{
	op_t* o = &s_ops[s_nops++];
	o->name = name; o->lower = lower; o->word = word; o->wkind = wkind;
	o->reads_acc = racc; o->efu = efu; o->macro_ok = macro_ok;
}

static void xp_build_ops(void)
{
	unsigned f, c, i;
	for (f = 0; f < 48; f++)
	{
		/* MADD/MSUB families read ACC */
		int racc = (f >= 8 && f < 16) || f == 33 || f == 35 || f == 37 || f == 39 || f == 41 || f == 45 || f == 46;
		xp_add(s_prim_names[f], 0, f, W_FD, racc, 0, 1);
	}
	for (c = 0; c < 4; c++)
		for (i = 0; i < 12; i++)
		{
			const char* n = s_spec_names[c][i];
			int wk = W_ACC, racc = 0;
			if (!n || !strcmp(n, "NOP"))
				continue;
			if (i == 4 || i == 5 || !strcmp(n, "ABS")) wk = W_FT;
			if (!strcmp(n, "CLIP")) wk = W_NONE;
			if (i == 2 || i == 3 || !strcmp(n, "MADDAq") || !strcmp(n, "MSUBAq") || !strcmp(n, "MADDA") ||
				!strcmp(n, "MSUBA") || !strcmp(n, "MADDAi") || !strcmp(n, "MSUBAi"))
				racc = 1;
			xp_add(n, 0, (i << 6) | (0x3Cu + c), wk, racc, 0, 1);
		}
	xp_add("L.MOVE",  1, C_MOVE,  W_FT, 0, 0, 1);
	xp_add("L.MR32",  1, C_MR32,  W_FT, 0, 0, 1);
	xp_add("L.MFIR",  1, C_MFIR,  W_FT, 0, 0, 1);
	xp_add("L.MFP",   1, C_MFP,   W_FT, 0, 1, 0);
	xp_add("L.DIV",   1, C_DIV,   W_Q,  0, 0, 1);
	xp_add("L.SQRT",  1, C_SQRT,  W_Q,  0, 0, 1);
	xp_add("L.RSQRT", 1, C_RSQRT, W_Q,  0, 0, 1);
	xp_add("L.ESADD", 1, 0x73Cu, W_P, 0, 1, 0);
	xp_add("L.ERSADD",1, 0x73Du, W_P, 0, 1, 0);
	xp_add("L.ELENG", 1, 0x73Eu, W_P, 0, 1, 0);
	xp_add("L.ERLENG",1, 0x73Fu, W_P, 0, 1, 0);
	xp_add("L.EATANxy",1,0x77Cu, W_P, 0, 1, 0);
	xp_add("L.EATANxz",1,0x77Du, W_P, 0, 1, 0);
	xp_add("L.ESUM",  1, 0x77Eu, W_P, 0, 1, 0);
	xp_add("L.ESQRT", 1, 0x7BCu, W_P, 0, 1, 0);
	xp_add("L.ERSQRT",1, 0x7BDu, W_P, 0, 1, 0);
	xp_add("L.ERCPR", 1, 0x7BEu, W_P, 0, 1, 0);
	xp_add("L.ESIN",  1, 0x7FCu, W_P, 0, 1, 0);
	xp_add("L.EATAN", 1, 0x7FDu, W_P, 0, 1, 0);
	xp_add("L.EEXP",  1, 0x7FEu, W_P, 0, 1, 0);
}

/* ft, fs, fd */
static const unsigned s_shapes[][3] = {
	{3, 2, 1}, {2, 2, 1}, {3, 2, 2}, {3, 2, 3}, {2, 2, 2},
};
#define NSHAPES 5
static const unsigned s_masks[] = {0xF, 0x8, 0x5, 0x1, 0xE};
#define NMASKS 5
static const char* const s_where[] = {"VU0", "VU1", "COP2"};

static unsigned s_seed[33][4]; /* 32 = ACC */
static unsigned s_q = 0x3f805678u, s_p = 0xbf80abcdu, s_i = 0x3fa01234u;
static unsigned s_rng = 0x2545F491u;

static unsigned xp_rand(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
	return s_rng;
}

/* mantissas whose products with themselves or each other carry */
static const unsigned s_carry_mant[] = {0x490fdbu, 0x4ccccdu, 0x7fffffu, 0x6a09e6u, 0x5db3d7u, 0x400001u};

/* the edge pass draws an eighth of its exponents at 255 and an eighth
 * each from the top and bottom few, where products overflow and
 * underflow and the adder saturates */
static int s_edge;

static unsigned xp_value(void)
{
	unsigned r = xp_rand();
	unsigned sign = (r & 1u) << 31;
	unsigned sel = s_edge ? ((r >> 12) & 7u) : 7u;
	unsigned e = sel == 0 ? 255u
		: sel == 1 ? 254u - ((r >> 16) & 3u)
		: sel == 2 ? 1u + ((r >> 16) & 3u)
		: 112u + ((r >> 1) % 32u); /* 2^-15 .. 2^16 */
	unsigned m = ((r >> 8) & 3u) ? (xp_rand() & 0x7FFFFFu) : s_carry_mant[(r >> 10) % 6u];
	return sign | (e << 23) | m;
}

static void xp_make_seed(void)
{
	unsigned r, l;
	for (r = 0; r < 33; r++)
		for (l = 0; l < 4; l++)
			s_seed[r][l] = xp_value();
	memcpy(s_seed[27], s_seed[2], 16);
	memcpy(s_seed[26], s_seed[3], 16);
	s_seed[0][0] = s_seed[0][1] = s_seed[0][2] = 0; s_seed[0][3] = 0x3f800000u;
	s_i = xp_value();
	s_q = xp_value();
}

typedef struct
{
	unsigned vf[32][4];
	unsigned acc[4];
	unsigned q, p;
} state_t;

static int s_fail[2];
static unsigned s_accobs;
static unsigned s_prepacc;
static vu_prep_t* s_vu_prep;
static vu_exec_t* s_vu_exec;
static ee_prep_t* s_ee_prep;
static ee_exec_t* s_ee_exec;
static vu_clamp_t* s_vu_clamp;
static vu_regs_t* s_vu_regs;

static unsigned xp_opword(const op_t* o, unsigned mask, const unsigned* sh)
{
	if (o->lower)
	{
		unsigned code = o->word;
		if (code == C_DIV || code == C_RSQRT)   /* fs.fsf / ft.ftf */
			return LOWER(code, ((mask & 3) | (((mask >> 2) & 3) << 2)), sh[0], sh[1]);
		if (code == C_SQRT)
			return LOWER(code, (((mask >> 2) & 3) << 2), sh[0], 0);
		if (code == C_MFIR)
			return LOWER(code, mask, sh[0], 5); /* vi5 */
		if (code == C_MFP)
			return LOWER(code, mask, sh[0], 0);
		/* vector EFU ops: dest is .xyz (ESUM .xyzw), the only encoding
		 * the architecture defines */
		if ((code >= 0x73Cu && code <= 0x73Fu) || code == 0x77Cu || code == 0x77Du)
			return LOWER(code, 0xEu, 0, sh[1]);
		if (code == 0x77Eu)
			return LOWER(code, 0xFu, 0, sh[1]);
		if (code >= 0x73Cu) /* scalar EFU ops: fsf in dest bits 21-22 */
			return LOWER(code, mask & 3, 0, sh[1]);
		return LOWER(code, mask, sh[0], sh[1]);
	}
	if ((o->word & 0x3Fu) >= 0x3Cu)
		return (mask << 21) | (sh[0] << 16) | (sh[1] << 11) | o->word;
	return (mask << 21) | (sh[0] << 16) | (sh[1] << 11) | (sh[2] << 6) | o->word;
}

/* runs a program; where 0/1 = micro VU0/VU1, 2 = COP2 macro */
static void xp_run(int where, int interp, const op_t* o, unsigned mask, const unsigned* sh,
	int cache, int with_op, state_t* out)
{
	const unsigned s1 = sh[1], s2 = sh[0];
	unsigned opw = xp_opword(o, mask, sh);
	unsigned r, l;
	if (where < 2)
	{
		static unsigned char io[IO_SIZE];
		unsigned prog[16];
		unsigned n = 0;
		/* pair 0/1: caching */
		if (cache == 1)
		{
			prog[n++] = MOVE(0xF, 29, s1); prog[n++] = UNOP;
			prog[n++] = MOVE(0xF, 28, s2); prog[n++] = UNOP;
		}
		else if (cache == 2)
		{
			prog[n++] = MOVE(0xF, s1, 27); prog[n++] = s_prepacc;
			prog[n++] = MOVE(0xF, s2, 26); prog[n++] = UNOP;
		}
		else
		{
			prog[n++] = LNOP; prog[n++] = UNOP;
			prog[n++] = LNOP; prog[n++] = UNOP;
		}
		if (o->lower) { prog[n++] = with_op ? opw : LNOP; prog[n++] = UNOP; }
		else          { prog[n++] = LNOP; prog[n++] = with_op ? opw : UNOP; }
		if (o->wkind == W_Q) { prog[n++] = LOWER(C_WAITQ, 0, 0, 0); prog[n++] = UNOP; }
		if (o->wkind == W_P) { prog[n++] = LOWER(C_WAITP, 0, 0, 0); prog[n++] = UNOP; }
		prog[n++] = MOVE(0xF, 31, s1); prog[n++] = s_accobs ? ((s_accobs << 21) | (10u << 6) | 0x3Cu) : UNOP;
		prog[n++] = MOVE(0xF, 30, s2); prog[n++] = UNOP | EBIT;
		prog[n++] = LNOP; prog[n++] = UNOP;

		memset(io, 0, sizeof(io));
		for (r = 0; r < 32; r++)
			for (l = 0; l < 4; l++)
				xp_put32(io + IO_VF(r, l), s_seed[r][l]);
		for (r = 1; r < 16; r++)
			xp_put32(io + IO_VI(r), r * 3);
		xp_put32(io + IO_VI(21), s_i);
		for (l = 0; l < 4; l++)
			xp_put32(io + IO_ACC(l), s_seed[32][l]);
		xp_put32(io + IO_Q, s_q);
		xp_put32(io + IO_P, s_p);
		s_vu_prep(where, interp, (const unsigned char*)prog, n * 4);
		s_vu_exec(where, interp, io, 256);
		for (r = 0; r < 32; r++)
			for (l = 0; l < 4; l++)
				out->vf[r][l] = xp_get32(io + IO_VF(r, l));
		for (l = 0; l < 4; l++)
			out->acc[l] = xp_get32(io + IO_ACC(l));
		out->q = xp_get32(io + IO_Q);
		out->p = xp_get32(io + IO_P);
	}
	else
	{
		static unsigned char eio[172];
		static unsigned char rg[RG_SIZE];
		unsigned prog[16];
		unsigned n = 0;
		prog[n++] = (0x10u << 26) | (0x04u << 21) | (9u << 16) | (12u << 11); /* mtc0 t1, status */
		if (cache == 1)
		{
			prog[n++] = COP2CO(MOVE(0xF, 29, s1) & 0x01FFFFFFu);
			prog[n++] = COP2CO(MOVE(0xF, 28, s2) & 0x01FFFFFFu);
		}
		else if (cache == 2)
		{
			prog[n++] = COP2CO(MOVE(0xF, s1, 27) & 0x01FFFFFFu);
			prog[n++] = COP2CO(MOVE(0xF, s2, 26) & 0x01FFFFFFu);
			prog[n++] = COP2CO(s_prepacc);
		}
		if (with_op)
			prog[n++] = COP2CO(opw & 0x01FFFFFFu);
		if (o->wkind == W_Q)
			prog[n++] = COP2CO(LOWER(C_WAITQ, 0, 0, 0) & 0x01FFFFFFu);
		if (s_accobs)
			prog[n++] = COP2CO((s_accobs << 21) | (10u << 6) | 0x3Cu);
		prog[n++] = COP2CO(MOVE(0xF, 31, s1) & 0x01FFFFFFu);
		prog[n++] = COP2CO(MOVE(0xF, 30, s2) & 0x01FFFFFFu);
		prog[n++] = 0x1000FFFFu;
		prog[n++] = 0;
		s_ee_prep(prog, n);
		memset(rg, 0, sizeof(rg));
		for (r = 0; r < 32; r++)
			for (l = 0; l < 4; l++)
				xp_put32(rg + r * 16 + l * 4, s_seed[r][l]);
		for (l = 0; l < 4; l++)
			xp_put32(rg + 512 + l * 4, s_seed[32][l]);
		xp_put32(rg + 528, s_q);
		xp_put32(rg + 532, s_p);
		xp_put32(rg + 536, s_i);
		s_vu_regs(0, 1, rg);
		memset(eio, 0, sizeof(eio));
		xp_put32(eio + 148, 0x70400000u); /* r9: CU0..2, BEV */
		xp_put32(eio + 140, 5 * 3);       /* unused */
		s_ee_exec(interp, eio, n);
		s_vu_regs(0, 0, rg);
		for (r = 0; r < 32; r++)
			for (l = 0; l < 4; l++)
				out->vf[r][l] = xp_get32(rg + r * 16 + l * 4);
		for (l = 0; l < 4; l++)
			out->acc[l] = xp_get32(rg + 512 + l * 4);
		out->q = xp_get32(rg + 528);
		out->p = xp_get32(rg + 532);
	}
}


static long s_cases;
static int s_printed;
static int s_executed[160];

/* the div pass's ops: DIV, SQRT, RSQRT, and the EFU ops the interpreter
 * runs through the divider's model */
static int xp_divop(const op_t* o)
{
	return o->wkind == W_Q || !strcmp(o->name, "L.ESQRT") || !strcmp(o->name, "L.ERSQRT") ||
		!strcmp(o->name, "L.ERCPR");
}

/* per-op/mode failure summary */
static int s_opfail[160][3]; /* op, where */
static const char* s_opt_name = "";

#define LBIT(l) (8u >> (l))

static void xp_case(int where, int oi, unsigned mask, const unsigned* sh, int cache)
{
	const op_t* o = &s_ops[oi];
	state_t ref, rec, itp;
	unsigned r, l;
	char name[16];

	xp_run(where, 0, o, mask, sh, cache, 0, &ref);
	xp_run(where, 0, o, mask, sh, cache, 1, &rec);
	xp_run(where, 1, o, mask, sh, cache, 1, &itp);
	s_cases++;

	for (r = 1; r < 33; r++)
		for (l = 0; l < 4; l++)
		{
			const unsigned t = (r == 32) ? rec.acc[l] : rec.vf[r][l];
			const unsigned i = (r == 32) ? itp.acc[l] : itp.vf[r][l];
			const unsigned f = (r == 32) ? ref.acc[l] : ref.vf[r][l];
			if (t != f)
				s_executed[oi] = 1;
			if (t != i)
			{
				if (r == 32) strcpy(name, "ACC");
				else sprintf(name, "vf%u", r);
				s_fail[0]++;
				s_opfail[oi][where]++;
				if (s_printed++ < 40)
					printf("  FAIL %s %s %-7s mask=%x ft=%u fs=%u fd=%u cache=%d %s.%c: rec %08x, interpreter %08x\n",
						s_opt_name, s_where[where], o->name, mask, sh[0], sh[1], sh[2], cache, name, "xyzw"[l], t, i);
			}
		}
	if (o->wkind == W_Q || o->wkind == W_P)
	{
		const unsigned t = o->wkind == W_Q ? rec.q : rec.p;
		const unsigned i = o->wkind == W_Q ? itp.q : itp.p;
		if (t != (o->wkind == W_Q ? ref.q : ref.p))
			s_executed[oi] = 1;
		if (t != i)
		{
			s_fail[0]++;
			s_opfail[oi][where]++;
			if (s_printed++ < 40)
				printf("  FAIL %s %s %-7s mask=%x ft=%u fs=%u cache=%d %c: rec %08x, interpreter %08x\n",
					s_opt_name, s_where[where], o->name, mask, sh[0], sh[1], cache,
					o->wkind == W_Q ? 'Q' : 'P', t, i);
		}
	}
}

static const char* const s_onoff[] = {"disabled", "enabled"};

/* DIV, SQRT and RSQRT without VU Exact Divide. DIV: four console rows
 * (TechBlackouTT's VU1DIVR captures on a retail SCPH-90001 Slim, issue
 * #197), then eight of the divider model where its last digit is the
 * likelier one, truncated and one ulp up, in both quotient widths and
 * every sign. SQRT: eight of the model's roots, both exponent parities,
 * truncated and +1. RSQRT: eight of the model's, its root and its
 * quotient each truncated and +1. Then the EFU's ESQRT, ERSQRT and
 * ERCPR (VU1, into P), four rows each. */
static const unsigned s_divrows[40][4] = {
	{ 0, 0x3F800000u, 0x42800000u, 0x3C800000u }, { 0, 0x3F800000u, 0x426C0000u, 0x3C8AD8F3u },
	{ 0, 0x3F800000u, 0x42380000u, 0x3CB21643u }, { 0, 0x3F800000u, 0x42740000u, 0x3C864B8Bu },
	{ 0, 0xC227C491u, 0x405A021Bu, 0xC145011Cu }, /* 24-bit, truncated */
	{ 0, 0xB8C1E9B2u, 0xB8E385E6u, 0x3F5A2EE3u }, /* 24-bit, truncated */
	{ 0, 0x399E2F28u, 0xC0F6F356u, 0xB823FB19u }, /* 24-bit, +1 */
	{ 0, 0xB938ED46u, 0xB87F483Fu, 0x40397263u }, /* 24-bit, +1 */
	{ 0, 0xB954424Eu, 0xBD41EEF0u, 0x3B8C1866u }, /* 25-bit, truncated */
	{ 0, 0x3AC2F094u, 0xC4BD98FFu, 0xB5839B46u }, /* 25-bit, truncated */
	{ 0, 0xB8DF021Du, 0xBA104F3Eu, 0x3E45CDEBu }, /* 25-bit, +1 */
	{ 0, 0x3F94A12Eu, 0xBF935298u, 0xBF8122B4u }, /* 25-bit, +1 */
	{ 1, 0, 0x3DDCD3B0u, 0x3EA81FDEu }, /* odd exponent, truncated */
	{ 1, 0, 0x41D0D408u, 0x40A37E40u }, /* odd exponent, truncated */
	{ 1, 0, 0x3DDFA981u, 0x3EA93349u }, /* odd exponent, +1 */
	{ 1, 0, 0x439E4598u, 0x418E555Au }, /* odd exponent, +1 */
	{ 1, 0, 0x3B6D29B2u, 0x3D7666C8u }, /* even exponent, truncated */
	{ 1, 0, 0x391901C1u, 0x3C45E9DBu }, /* even exponent, truncated */
	{ 1, 0, 0x390270D8u, 0x3C36BCB2u }, /* even exponent, +1 */
	{ 1, 0, 0x3E4210A7u, 0x3EDEE43Eu }, /* even exponent, +1 */
	{ 2, 0xBB280062u, 0x3DDCD3B0u, 0xBBFFD00Fu }, /* root truncated, quotient truncated */
	{ 2, 0x3F18B007u, 0x3B6D29B2u, 0x411EA2B1u }, /* root truncated, quotient truncated */
	{ 2, 0x37929F8Fu, 0x41D0D408u, 0x366595BBu }, /* root truncated, quotient +1 */
	{ 2, 0x40C26748u, 0x37B4CFE8u, 0x44A3911Au }, /* root truncated, quotient +1 */
	{ 2, 0x3EC370E1u, 0x3DDFA981u, 0x3F93D9DBu }, /* root +1, quotient truncated */
	{ 2, 0x3A39262Cu, 0x390270D8u, 0x3D81B084u }, /* root +1, quotient truncated */
	{ 2, 0x3BAEACF6u, 0x439E4598u, 0x399D15D4u }, /* root +1, quotient +1 */
	{ 2, 0x3E175756u, 0x3E4210A7u, 0x3EADD24Bu }, /* root +1, quotient +1 */
	{ 3, 0, 0x4163E3E4u, 0x40718959u }, /* truncated */
	{ 3, 0, 0x3B4F41D8u, 0x3D6657C7u }, /* truncated */
	{ 3, 0, 0x482887C5u, 0x43CFB5F6u }, /* +1 */
	{ 3, 0, 0x3F919F50u, 0x3F8886F2u }, /* +1 */
	{ 4, 0, 0xC3B5C6F3u, 0x3D56D200u }, /* root truncated, quotient +1 */
	{ 4, 0, 0xC899F576u, 0x3AE96C27u }, /* root truncated, quotient +1 */
	{ 4, 0, 0xB82B02FCu, 0x431C9BF0u }, /* root +1, quotient truncated */
	{ 4, 0, 0xB9773645u, 0x42824157u }, /* root +1, quotient +1 */
	{ 5, 0, 0x35D6569Eu, 0x4918E139u }, /* truncated */
	{ 5, 0, 0x3213BDFFu, 0x4CDDCAB2u }, /* truncated */
	{ 5, 0, 0xBBA6BF89u, 0xC344830Bu }, /* +1 */
	{ 5, 0, 0xB8DE77B9u, 0xC6134B17u }, /* +1 */
};
static const unsigned s_ndivrows = 40;

static void xp_divrows(int nwhere)
{
	static const char* const names[6] = { "L.DIV", "L.SQRT", "L.RSQRT", "L.ESQRT", "L.ERSQRT", "L.ERCPR" };
	static const unsigned sh[3] = { 2, 1, 0 }; /* ft vf2, fs vf1 */
	int where, oi[6], k, j;
	for (j = 0; j < 6; j++)
		for (oi[j] = 0; oi[j] < s_nops; oi[j]++)
			if (!strcmp(s_ops[oi[j]].name, names[j]))
				break;
	for (where = 0; where < nwhere; where++)
		for (k = 0; k < (int)s_ndivrows; k++)
		{
			const unsigned* row = s_divrows[k];
			const int efu = row[0] >= 3; /* VU1 only, Fs in, P out */
			state_t rec;
			if (efu && where != 1)
				continue;
			memset(s_seed, 0, sizeof(s_seed));
			s_seed[1][0] = efu ? row[2] : row[1];
			s_seed[2][0] = row[2];
			xp_run(where, 0, &s_ops[oi[row[0]]], 0, sh, 0, 1, &rec);
			s_cases++;
			if ((efu ? rec.p : rec.q) != row[3])
			{
				s_fail[0]++;
				printf("  FAIL div rows %s %s %08x %08x: %s %08x, rec %08x\n", s_where[where], names[row[0]] + 2,
					row[1], row[2], k < 4 ? "console" : "model", row[3], efu ? rec.p : rec.q);
			}
		}
}

int main(int argc, char** argv)
{
	char path[1100];
	XP_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_simple_t *init_fn, *deinit_fn, *unload_game;
	retro_load_game_t* load_game;
	void (*set_video)(retro_video_refresh_t);
	retro_simple_t* game_started;
	int where, oi, cache, opt, missing = 0, nwhere = 3;
	unsigned m, s, rep;

	if (argc < 3)
	{
		fprintf(stderr, "usage: vuexact <path-to-core> <scratch-dir> [micro]\n");
		return 1;
	}
	if (argc > 3 && !strcmp(argv[3], "micro"))
		nwhere = 2;
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "vuexact: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	sprintf(path, "%s/pcsx2", s_system_dir); xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir); xp_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_vuexact.bin", s_system_dir);
	if (!xp_write_bios(path))
	{
		fprintf(stderr, "vuexact: cannot write %s\n", path);
		return 1;
	}

	h = xp_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "vuexact: cannot load %s\n", argv[1]);
		return 1;
	}
	set_environment = (retro_set_environment_t*)xp_sym(h, "retro_set_environment");
	init_fn         = (retro_simple_t*)xp_sym(h, "retro_init");
	deinit_fn       = (retro_simple_t*)xp_sym(h, "retro_deinit");
	unload_game     = (retro_simple_t*)xp_sym(h, "retro_unload_game");
	load_game       = (retro_load_game_t*)xp_sym(h, "retro_load_game");
	set_video       = (void (*)(retro_video_refresh_t))xp_sym(h, "retro_set_video_refresh");
	s_vu_prep  = (vu_prep_t*)xp_sym(h, "ps2_audit_vu_prep");
	s_vu_exec  = (vu_exec_t*)xp_sym(h, "ps2_audit_vu_exec");
	s_ee_prep  = (ee_prep_t*)xp_sym(h, "ps2_audit_ee_prep");
	s_ee_exec  = (ee_exec_t*)xp_sym(h, "ps2_audit_ee_exec");
	s_vu_clamp = (vu_clamp_t*)xp_sym(h, "ps2_audit_vu_clamp");
	s_vu_regs  = (vu_regs_t*)xp_sym(h, "ps2_audit_vu_regs");
	game_started = (retro_simple_t*)xp_sym(h, "ps2_audit_ee_game_started");
	if (!set_environment || !init_fn || !deinit_fn || !unload_game || !load_game || !set_video ||
		!s_vu_prep || !s_vu_exec || !s_ee_prep || !s_ee_exec || !s_vu_clamp || !s_vu_regs)
	{
		fprintf(stderr, "vuexact: core is missing an export\n");
		return 2;
	}
	set_environment(xp_environment);
	set_video(xp_video);
	init_fn();
	xp_build_ops();

	/* accurate add/sub and exact multiply on; two passes, two seed
	 * streams, then the edge pass. The div pass checks DIV, SQRT and
	 * RSQRT's Q, and ESQRT, ERSQRT and ERCPR's P, with exact divide on,
	 * on edge seeds. */
	for (opt = 0; opt < 4; opt++)
	{
		const int divpass = opt == 3;
		s_acc_addsub = s_onoff[1];
		s_exact_mul  = s_onoff[1];
		s_exact_div  = s_onoff[divpass];
		s_edge       = opt >= 2;
		s_opt_name   = divpass ? "div" : opt == 2 ? "edge" : opt ? "pass2" : "pass1";
		s_prepacc = 0x01E00000u | (25u << 11) | (6u << 6) | 0x3Fu; /* MULAw.xyzw vf25, vf0w */
		if (!load_game(NULL))
		{
			fprintf(stderr, "vuexact: retro_load_game failed\n");
			return 3;
		}
		if (game_started)
			game_started();
		s_vu_clamp(0, 1);
		s_vu_clamp(1, 1);
		for (where = 0; where < nwhere; where++)
			for (oi = 0; oi < s_nops; oi++)
			{
				const op_t* o = &s_ops[oi];
				const int opm = !strcmp(o->name, "OPMULA") || !strcmp(o->name, "OPMSUB");
				if (divpass ? !xp_divop(o) : o->lower)
					continue;
				if (o->efu && where != 1)
					continue;
				if (where == 2 && !o->macro_ok)
					continue;
				/* clamp mode 1 clamps COP2 MADDw's ACC on purpose, a game
				 * fix the interpreter does not share: its edge cases run
				 * unclamped */
				if (s_edge && where == 2 && !strcmp(o->name, "MADDw"))
					s_vu_clamp(0, 0);
				for (m = 0; m < NMASKS; m++)
				{
					if (opm && s_masks[m] != 0xE)
						continue;
					for (s = 0; s < NSHAPES; s++)
						for (cache = 0; cache < 3; cache++)
							for (rep = 0; rep < 2; rep++)
							{
								xp_make_seed();
								memcpy(s_seed[27], s_seed[s_shapes[s][1]], 16);
								memcpy(s_seed[26], s_seed[s_shapes[s][0]], 16);
								xp_case(where, oi, s_masks[m], s_shapes[s], cache);
							}
				}
				s_vu_clamp(0, 1);
			}
		unload_game();
	}

	/* the div rows: exact divide off */
	s_exact_div = s_onoff[0];
	if (!load_game(NULL))
	{
		fprintf(stderr, "vuexact: retro_load_game failed\n");
		return 3;
	}
	if (game_started)
		game_started();
	xp_divrows(nwhere);
	unload_game();

	for (oi = 0; oi < s_nops; oi++)
	{
		if (s_ops[oi].lower && !xp_divop(&s_ops[oi]))
			continue;
		if (!s_executed[oi] && s_ops[oi].wkind != W_NONE) /* CLIP writes only the clip flag */
		{
			printf("  FAIL %s never changed its result: its programs did not run\n", s_ops[oi].name);
			missing++;
		}
		if (s_opfail[oi][0] || s_opfail[oi][1] || s_opfail[oi][2])
			printf("  %-8s VU0 %d VU1 %d COP2 %d lanes differ\n", s_ops[oi].name,
				s_opfail[oi][0], s_opfail[oi][1], s_opfail[oi][2]);
	}
	printf("vuexact: %ld programs, %d lanes differ from the interpreter\n", s_cases, s_fail[0]);
	fflush(stdout);
	deinit_fn();
	return (s_fail[0] || missing) ? 1 : 0;
}
