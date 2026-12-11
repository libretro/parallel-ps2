/* statebound: retro_serialize writes nothing past the size it is given.
 *
 * The frontend hands retro_serialize a buffer and its size, the size
 * retro_serialize_size() gave. That size is not the state's: the CPU and
 * subsystem blocks are not sized ahead and have room set aside for them,
 * and what the GIF paths hold at the moment the state is taken can outgrow
 * it. The subsystem blocks after them (SPU2, PAD, GS) are then past the
 * end. The writer knows (its SaveStateBase is fixed to the buffer), but
 * each of those blocks used to be handed its pointer and written all the
 * same, and the 4 MB GS block ran past the frontend's buffer.
 *
 * Here the state is the one that does not fit, the other way round: the
 * same machine, saved into buffers from the size retro_serialize_size()
 * gives down to 16 MB less, in 256 KB steps. Everything from the size
 * given to the end of the allocation is a pattern, and none of it may
 * change, whether the state fits or the call fails. The full size must
 * succeed, and some of the smaller ones must fail, or the sweep never
 * got to a state that does not fit.
 *
 * The gap between the emulator's blocks and the ones at the end is
 * cleared for a state that leaves the emulator, so the same machine gives
 * the same bytes, and left as it was for a runahead state, which nothing
 * but the emulator reads: clearing it cost several MB of writes a frame.
 * Both kinds load, and the machine they load is the one saved.
 *
 * The core is driven through its libretro exports on a synthetic BIOS
 * image (the EE turns on a display and feeds the GIF forever, as in
 * tests/secondload) with the software renderer.
 *
 * Usage: statebound <path-to-core> <scratch-dir> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <libretro.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define SB_HANDLE HMODULE
#define sb_dlopen(p) LoadLibraryA(p)
#define sb_mkdir(p) _mkdir(p)
#else
#include <dlfcn.h>
#include <sys/stat.h>
#define SB_HANDLE void*
#define sb_dlopen(p) dlopen((p), RTLD_NOW | RTLD_LOCAL)
#define sb_mkdir(p) mkdir((p), 0755)
#endif

#define SB_FRAMES  60
#define SB_STEP    (256u * 1024u)
#define SB_STEPS   64u
#define SB_GUARD   0xA5

typedef void (*sb_fn_t)(void);
typedef void retro_set_environment_t(retro_environment_t);
typedef void retro_set_video_refresh_t(retro_video_refresh_t);
typedef void retro_set_audio_sample_t(retro_audio_sample_t);
typedef void retro_set_audio_sample_batch_t(retro_audio_sample_batch_t);
typedef void retro_set_input_poll_t(retro_input_poll_t);
typedef void retro_set_input_state_t(retro_input_state_t);
typedef void retro_simple_t(void);
typedef bool retro_load_game_t(const struct retro_game_info*);
typedef size_t retro_serialize_size_t(void);
typedef bool retro_serialize_t(void*, size_t);
typedef void* retro_get_memory_data_t(unsigned);
typedef size_t retro_get_memory_size_t(unsigned);

static char s_system_dir[1024];
static const char* s_memory = "32MB";
static bool s_memory_option_seen;
static bool s_expansion_option_seen;

/* GetProcAddress already returns a function pointer; POSIX dlsym returns
 * an object pointer, copied across as lrps2_smoke does. */
static sb_fn_t sb_sym(SB_HANDLE h, const char* name)
{
#ifdef _WIN32
	return (sb_fn_t)GetProcAddress(h, name);
#else
	void* obj = dlsym(h, name);
	sb_fn_t fn = 0;
	memcpy(&fn, &obj, sizeof(fn));
	return fn;
#endif
}

/* The core says why a state is refused at ERROR: only warnings and up,
 * and that one is expected many times here. */
static void sb_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN || (level == RETRO_LOG_ERROR && strstr(fmt, "does not fit")))
		return;
	va_start(ap, fmt);
	printf("  [core] ");
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

static void sb_video(const void* d, unsigned w, unsigned h, size_t p) { (void)d; (void)w; (void)h; (void)p; }
static void sb_audio(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t sb_audio_batch(const int16_t* d, size_t f) { (void)d; return f; }
static void sb_poll(void) { }
static int16_t sb_input(unsigned p, unsigned d, unsigned i, unsigned id)
{
	(void)p; (void)d; (void)i; (void)id;
	return 0;
}

/* What GET_SAVESTATE_CONTEXT answers. */
static int s_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;

static bool sb_environment(unsigned cmd, void* data)
{
	struct retro_variable* var;
	switch (cmd)
	{
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
		{
			const struct retro_core_options_v2* opts = cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 ?
				(const struct retro_core_options_v2*)data :
				((const struct retro_core_options_v2_intl*)data)->us;
			const struct retro_core_option_v2_definition* def = opts->definitions;
			for (; def->key; def++)
				if (!strcmp(def->key, "pcsx2_system_memory"))
					s_memory_option_seen = !strcmp(def->desc_categorized, "System Memory") &&
						!strcmp(def->default_value, "32MB") &&
						!strcmp(def->values[0].value, "32MB") &&
						!strcmp(def->values[1].value, "128MB + 8MB IOP (TOOL)") &&
						def->values[2].value == NULL;
			for (def = opts->definitions; def->key; def++)
				if (!strcmp(def->key, "pcsx2_patch_ttt_expansion_ram"))
					s_expansion_option_seen = !strcmp(def->desc_categorized, "Expansion RAM Enhancements") &&
											  !strcmp(def->default_value, "Auto") && !strcmp(def->values[0].value, "Auto") &&
											  !strcmp(def->values[1].value, "Off") && def->values[2].value == NULL;
			return true;
		}
		case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
			*(int*)data = s_ctx;
			return true;
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
			((struct retro_log_callback*)data)->log = sb_log;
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
			if      (!strcmp(var->key, "pcsx2_bios"))     var->value = "lrps2_statebound.bin";
			else if (!strcmp(var->key, "pcsx2_renderer")) var->value = "Software (SW)";
			else if (!strcmp(var->key, "pcsx2_system_memory")) var->value = s_memory;
			else if (!strcmp(var->key, "pcsx2_fastboot")) var->value = "disabled";
			else if (!strcmp(var->key, "pcsx2_shared_memory_cards")) var->value = "enabled";
			return var->value != NULL;
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*(bool*)data = false;
			return true;
		default:
			return false;
	}
}

static void sb_put32(unsigned char* p, unsigned v)
{
	p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

/* MIPS encodings for the reset program: t0 = 8, t1 = 9, t2 = 10. */
#define SB_LUI(rt, imm)       (0x3C000000u | ((rt) << 16) | ((imm) & 0xFFFFu))
#define SB_ORI(rt, rs, imm)   (0x34000000u | ((rs) << 21) | ((rt) << 16) | ((imm) & 0xFFFFu))
#define SB_DSLL32(rd, rt)     (0x0000003Cu | ((rt) << 16) | ((rd) << 11))
#define SB_DSRL32(rd, rt)     (0x0000003Eu | ((rt) << 16) | ((rd) << 11))
#define SB_OR(rd, rs, rt)     (0x00000025u | ((rs) << 21) | ((rt) << 16) | ((rd) << 11))
#define SB_SD(rt, off, base)  (0xFC000000u | ((base) << 21) | ((rt) << 16) | ((off) & 0xFFFFu))
#define SB_SW(rt, off, base)  (0xAC000000u | ((base) << 21) | ((rt) << 16) | ((off) & 0xFFFFu))
#define SB_LW(rt, off, base)  (0x8C000000u | ((base) << 21) | ((rt) << 16) | ((off) & 0xFFFFu))
#define SB_ANDI(rt, rs, imm)  (0x30000000u | ((rs) << 21) | ((rt) << 16) | ((imm) & 0xFFFFu))
#define SB_BNE(rs, rt, off)   (0x14000000u | ((rs) << 21) | ((rt) << 16) | ((off) & 0xFFFFu))
#define SB_B(off)             (0x10000000u | ((off) & 0xFFFFu))

static unsigned sb_emit(unsigned char* rom, unsigned pc, unsigned op)
{
	sb_put32(rom + pc, op);
	return pc + 4;
}

/* t1 = hi:lo, then store it at offset off from base. */
static unsigned sb_emit_store64(unsigned char* rom, unsigned pc, unsigned base,
	unsigned off, unsigned hi, unsigned lo)
{
	pc = sb_emit(rom, pc, SB_LUI(9, hi >> 16));
	pc = sb_emit(rom, pc, SB_ORI(9, 9, hi));
	pc = sb_emit(rom, pc, SB_DSLL32(9, 9));
	pc = sb_emit(rom, pc, SB_LUI(10, lo >> 16));
	pc = sb_emit(rom, pc, SB_ORI(10, 10, lo));
	pc = sb_emit(rom, pc, SB_DSLL32(10, 10));
	pc = sb_emit(rom, pc, SB_DSRL32(10, 10));
	pc = sb_emit(rom, pc, SB_OR(9, 9, 10));
	return sb_emit(rom, pc, SB_SD(9, off, base));
}

/* A 4MB image the core's BIOS scan accepts, as in tests/secondload: its
 * reset program turns on a 640x448 interlaced display of read circuit 1,
 * writes a two-quadword GIF packet (an A+D write of TEXFLUSH) to main
 * RAM, and sends it down the GIF DMA channel forever. */
static int sb_write_bios(const char* path)
{
	static unsigned char rom[4 * 1024 * 1024];
	FILE* f;
	unsigned pc, loop, wait;
	memset(rom, 0, sizeof(rom));
	/* The IOP starts at the reset vector too: it spins here (PRId 0x1F;
	 * the EE's is 0x2E20) instead of running the EE's program into its
	 * own address space. mfc0 t0, PRId; srl t0, t0, 8; bne t0, zero, 24 */
	pc = sb_emit(rom, 0, 0x40087800u);
	pc = sb_emit(rom, pc, 0x00084202u);
	pc = sb_emit(rom, pc, 0x15000003u);
	pc = sb_emit(rom, pc, 0);
	pc = sb_emit(rom, pc, 0x1000FFFFu);                                   /* the IOP: here for good  */
	pc = sb_emit(rom, pc, 0);
	/* Distinguish the upper IOP bank from the retail mirror through EE loads. */
	pc = sb_emit(rom, pc, SB_LUI(8, 0xBC1F));
	pc = sb_emit(rom, pc, SB_ORI(9, 0, 0x11));
	pc = sb_emit(rom, pc, SB_SW(9, 0, 8));
	pc = sb_emit(rom, pc, SB_LUI(10, 0xBC7F));
	pc = sb_emit(rom, pc, SB_ORI(9, 0, 0x22));
	pc = sb_emit(rom, pc, SB_SW(9, 0, 10));
	pc = sb_emit(rom, pc, SB_LW(9, 0, 8));
	pc = sb_emit(rom, pc, 0);
	pc = sb_emit(rom, pc, SB_LUI(10, 0xA000));
	pc = sb_emit(rom, pc, SB_SW(9, 0x1000, 10));
	pc = sb_emit(rom, pc, SB_LUI(8, 0xB200));                         /* t0 = GS privileged regs */
	pc = sb_emit_store64(rom, pc, 8, 0x00, 0, 0xFF25u);              /* PMODE: RC1, alpha FF    */
	pc = sb_emit_store64(rom, pc, 8, 0x20, 0, 1u);                   /* SMODE2: interlaced      */
	pc = sb_emit_store64(rom, pc, 8, 0x70, 0, 10u << 9);             /* DISPFB1: 640 wide       */
	pc = sb_emit_store64(rom, pc, 8, 0x80, 2559u | (447u << 12),     /* DISPLAY1                */
		636u | (50u << 12) | (3u << 23));
	pc = sb_emit(rom, pc, SB_LUI(11, strcmp(s_memory, "32MB") ? 0xA700 : 0xA010));                       /* t3 = RAM 0x100000       */
	pc = sb_emit_store64(rom, pc, 11, 0x00, 0x10000000u, 0x8001u);   /* GIFtag: NLOOP 1, EOP, NREG 1 */
	pc = sb_emit_store64(rom, pc, 11, 0x08, 0, 0xEu);                /* REGS: A+D               */
	pc = sb_emit_store64(rom, pc, 11, 0x10, 0, 0);                   /* data                    */
	pc = sb_emit_store64(rom, pc, 11, 0x18, 0, 0x3Fu);               /* address: TEXFLUSH       */
	pc = sb_emit(rom, pc, SB_LUI(10, 0xB000));                       /* D_CTRL = DMAE           */
	pc = sb_emit(rom, pc, SB_ORI(10, 10, 0xE000));
	pc = sb_emit(rom, pc, SB_ORI(9, 0, 1));
	pc = sb_emit(rom, pc, SB_SW(9, 0, 10));
	pc = sb_emit(rom, pc, SB_LUI(13, 0xB000));                       /* t5 = GIF DMA channel    */
	pc = sb_emit(rom, pc, SB_ORI(13, 13, 0xA000));
	pc = sb_emit(rom, pc, SB_LUI(12, strcmp(s_memory, "32MB") ? 0x0700 : 0x0010));                       /* t4 = MADR 0x100000      */
	pc = sb_emit(rom, pc, SB_ORI(14, 0, 2));                         /* t6 = QWC 2              */
	pc = sb_emit(rom, pc, SB_ORI(15, 0, 0x101));                     /* t7 = CHCR: DIR | STR    */
	loop = pc;
	pc = sb_emit(rom, pc, SB_SW(12, 0x10, 13));
	pc = sb_emit(rom, pc, SB_SW(14, 0x20, 13));
	pc = sb_emit(rom, pc, SB_SW(15, 0x00, 13));
	wait = pc;
	pc = sb_emit(rom, pc, SB_LW(9, 0, 13));
	pc = sb_emit(rom, pc, 0);
	pc = sb_emit(rom, pc, SB_ANDI(9, 9, 0x100));
	pc = sb_emit(rom, pc, SB_BNE(9, 0, (wait - (pc + 4)) >> 2));
	pc = sb_emit(rom, pc, 0);
	pc = sb_emit(rom, pc, SB_B((loop - (pc + 4)) >> 2));
	sb_emit(rom, pc, 0);
	memcpy(rom + 0x1000, "RESET", 5);  sb_put32(rom + 0x1000 + 12, 0x1000);
	memcpy(rom + 0x1010, "ROMDIR", 6); sb_put32(rom + 0x1010 + 12, 0x40);
	memcpy(rom + 0x1020, "ROMVER", 6); sb_put32(rom + 0x1020 + 12, 0x10);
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

/* The first byte past size that the call changed, or 0 when none did. */
static size_t sb_written_past(const unsigned char* buf, size_t size, size_t end)
{
	size_t i;
	for (i = end; i > size; i--)
		if (buf[i - 1] != SB_GUARD)
			return i - size;
	return 0;
}

/* The longest run of byte b in buf. */
static size_t sb_run(const unsigned char* buf, size_t size, unsigned char b)
{
	size_t i, run = 0, best = 0;
	for (i = 0; i < size; i++)
	{
		run = buf[i] == b ? run + 1 : 0;
		if (run > best)
			best = run;
	}
	return best;
}

#define SB_FILL 0x5Au
#define SB_GAP  (1024u * 1024u)

int main(int argc, char** argv)
{
	char path[1100];
	SB_HANDLE h;
	retro_set_environment_t* set_environment;
	retro_set_video_refresh_t* set_video;
	retro_set_audio_sample_t* set_audio;
	retro_set_audio_sample_batch_t* set_audio_batch;
	retro_set_input_poll_t* set_poll;
	retro_set_input_state_t* set_input;
	retro_simple_t *init_fn, *deinit_fn, *unload_game, *run;
	retro_load_game_t* load_game;
	retro_serialize_size_t* state_size;
	retro_serialize_t* save;
	retro_serialize_t* load;
	unsigned char *buf, *ref, *ram;
	retro_get_memory_data_t* memory_data;
	retro_get_memory_size_t* memory_size;
	size_t ram_size;
	size_t full, end, size, past;
	unsigned step, refused = 0, fit = 0, overran = 0;
	int frame, failed = 0;

	if (argc < 3)
	{
		fprintf(stderr, "usage: statebound <path-to-core> <scratch-dir>\n");
		return 1;
	}
#ifdef _WIN32
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
	if (strlen(argv[2]) + 48 > sizeof(s_system_dir))
	{
		fprintf(stderr, "statebound: scratch path too long\n");
		return 1;
	}
	strcpy(s_system_dir, argv[2]);
	if (argc > 3)
		s_memory = "128MB + 8MB IOP (TOOL)";
	sprintf(path, "%s/pcsx2", s_system_dir);
	sb_mkdir(path);
	sprintf(path, "%s/pcsx2/bios", s_system_dir);
	sb_mkdir(path);
	sprintf(path, "%s/pcsx2/bios/lrps2_statebound.bin", s_system_dir);
	if (!sb_write_bios(path))
	{
		fprintf(stderr, "statebound: cannot write %s\n", path);
		return 1;
	}

	h = sb_dlopen(argv[1]);
	if (!h)
	{
		fprintf(stderr, "statebound: cannot load %s\n", argv[1]);
		return 1;
	}
	set_environment = (retro_set_environment_t*)sb_sym(h, "retro_set_environment");
	set_video       = (retro_set_video_refresh_t*)sb_sym(h, "retro_set_video_refresh");
	set_audio       = (retro_set_audio_sample_t*)sb_sym(h, "retro_set_audio_sample");
	set_audio_batch = (retro_set_audio_sample_batch_t*)sb_sym(h, "retro_set_audio_sample_batch");
	set_poll        = (retro_set_input_poll_t*)sb_sym(h, "retro_set_input_poll");
	set_input       = (retro_set_input_state_t*)sb_sym(h, "retro_set_input_state");
	init_fn         = (retro_simple_t*)sb_sym(h, "retro_init");
	deinit_fn       = (retro_simple_t*)sb_sym(h, "retro_deinit");
	unload_game     = (retro_simple_t*)sb_sym(h, "retro_unload_game");
	run             = (retro_simple_t*)sb_sym(h, "retro_run");
	load_game       = (retro_load_game_t*)sb_sym(h, "retro_load_game");
	state_size      = (retro_serialize_size_t*)sb_sym(h, "retro_serialize_size");
	save            = (retro_serialize_t*)sb_sym(h, "retro_serialize");
	load            = (retro_serialize_t*)sb_sym(h, "retro_unserialize");
	if (!set_environment || !set_video || !set_audio || !set_audio_batch || !set_poll ||
		!set_input || !init_fn || !deinit_fn || !unload_game || !run || !load_game ||
		!state_size || !save || !load)
	{
		fprintf(stderr, "statebound: core is missing a libretro export\n");
		return 2;
	}

	set_environment(sb_environment);

	set_video(sb_video);
	set_audio(sb_audio);
	set_audio_batch(sb_audio_batch);
	set_poll(sb_poll);
	set_input(sb_input);
	init_fn();
	if (!s_memory_option_seen || !s_expansion_option_seen)
		return 6;
	if (!load_game(NULL))
	{
		fprintf(stderr, "statebound: retro_load_game failed\n");
		return 3;
	}
	for (frame = 0; frame < SB_FRAMES; frame++)
		run();

	memory_data = (retro_get_memory_data_t*)sb_sym(h, "retro_get_memory_data");
	memory_size = (retro_get_memory_size_t*)sb_sym(h, "retro_get_memory_size");
	ram = (unsigned char*)memory_data(RETRO_MEMORY_SYSTEM_RAM);
	ram_size = memory_size(RETRO_MEMORY_SYSTEM_RAM);
	if (!ram || ram_size != (argc > 3 ? 128u : 32u) * 1024u * 1024u)
		return 4;
	if (ram[0x1000] != (argc > 3 ? 0x11 : 0x22))
		return 5;
	ram[ram_size - 1] = 0x5a;
	full = state_size();
	end  = full + SB_STEP;
	buf  = (unsigned char*)malloc(end);
	if (!buf || full <= SB_STEPS * SB_STEP)
	{
		fprintf(stderr, "statebound: no buffer for a %lu-byte state\n", (unsigned long)full);
		return 3;
	}
	printf("statebound: retro_serialize_size() = %lu\n", (unsigned long)full);

	/* Step 0 is the size the core asked for, and the state must fit it. */
	for (step = 0; step <= SB_STEPS; step++)
	{
		bool ok;
		size = full - (size_t)step * SB_STEP;
		memset(buf + size, SB_GUARD, end - size);
		ok   = save(buf, size);
		past = sb_written_past(buf, size, end);
		if (past)
		{
			if (!overran)
				printf("  FAIL: given %lu bytes, retro_serialize wrote %lu bytes past them (%s)\n",
					(unsigned long)size, (unsigned long)past, ok ? "and returned true" : "and returned false");
			overran++;
		}
		if (ok)
			fit++;
		else
			refused++;
		if (step == 0 && !ok)
		{
			printf("  FAIL: the state does not fit the size retro_serialize_size() gave\n");
			failed = 1;
		}
	}
	printf("statebound: %u sizes from %lu down to %lu: %u fit, %u refused, %u written past\n",
		SB_STEPS + 1, (unsigned long)full, (unsigned long)size, fit, refused, overran);
	if (overran)
		failed = 1;
	if (!refused)
	{
		printf("  FAIL: every size fit, so no size the state does not fit was tried\n");
		failed = 1;
	}

	/* The gap, by the kind of state. */
	ref = (unsigned char*)malloc(full);
	if (!ref)
		return 3;
	memset(ref, 0, full);
	s_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
	if (!save(ref, full))
	{
		printf("  FAIL: the state does not save\n");
		failed = 1;
	}
	memset(buf, SB_FILL, full);
	if (!save(buf, full) || memcmp(buf, ref, full) != 0)
	{
		printf("  FAIL: a state for disk holds what its buffer held before\n");
		failed = 1;
	}
	{
		static const int kRunahead[] = {
			RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE,
			RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY
		};
		unsigned k;
		for (k = 0; k < 2; k++)
		{
			s_ctx = kRunahead[k];
			memset(buf, SB_FILL, full);
			if (!save(buf, full))
			{
				printf("  FAIL: a runahead state (context %d) does not save\n", s_ctx);
				failed = 1;
				continue;
			}
			if (sb_run(buf, full, SB_FILL) < SB_GAP)
			{
				printf("  FAIL: a runahead state (context %d) clears its gap\n", s_ctx);
				failed = 1;
			}
			if (!load(buf, full))
			{
				printf("  FAIL: a runahead state (context %d) does not load\n", s_ctx);
				failed = 1;
			}
			s_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
			memset(buf, 0, full);
			if (!save(buf, full) || memcmp(buf, ref, full) != 0)
			{
				printf("  FAIL: the machine a runahead state (context %d) loads "
					"is not the one saved\n", kRunahead[k]);
				failed = 1;
			}
		}
	}
	/* Last byte of active RAM survives a state round trip in both modes. */
	ram[ram_size - 1] = 0;
	if (!load(ref, full) || ram[ram_size - 1] != 0x5a)
		failed = 1;
	/* Changing only the memory-layout tag must reject before touching RAM. */
	memcpy(buf, ref, full);
	memset(buf, 0, 32);
	memcpy(buf, argc > 3 ? "BIOS" : "TOOL128", argc > 3 ? 4 : 8);
	ram[ram_size - 1] = 0x33;
	if (load(buf, full) || ram[ram_size - 1] != 0x33)
		failed = 1;
	printf("statebound: the gap is cleared for disk and left for runahead\n");
	free(ref);

	free(buf);
	unload_game();
	deinit_fn();
	if (!failed)
		printf("statebound: ok\n");
	return failed;
}
