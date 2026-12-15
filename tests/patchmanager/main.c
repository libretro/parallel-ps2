/* The Patch Manager's tables: see build.sh. */

#include <stdio.h>
#include <string.h>

#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/pose/generated.h"

/* Where an executable's code and data can be: above the low memory the
 * patches keep their own code in, inside the console's 32 MB. */
#define EXE_BEGIN 0x00100000u
#define EXE_END   0x02000000u

static int failures;
int check_ttt_floor(void);
int check_ttt_camera(void);
int check_rr5_display(void);
int check_rr5_options(void);
int check_pal_fps(void);

static void check(int ok, const char *what, unsigned a, unsigned b)
{
	if (ok)
		return;
	printf("FAIL: %s (%08X, %08X)\n", what, a, b);
	failures++;
}

/* The target of a j or jal at address, 0 for any other word. */
static uint32_t jump_target(uint32_t address, uint32_t word)
{
	const uint32_t op = word >> 26;
	if (op != 2 && op != 3)
		return 0;
	return ((address + 4) & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
}

static int has_address(const lrps2_patch_write_t *writes, size_t count, uint32_t address)
{
	size_t i;
	for (i = 0; i < count; i++)
	{
		if (writes[i].address == address)
			return 1;
	}
	return 0;
}

static void check_list(const lrps2_patch_write_t *writes, size_t count, unsigned fps, int has_code)
{
	size_t i, k;
	uint32_t cave_begin = LRPS2_PATCH_CAVE_END;
	uint32_t cave_end = LRPS2_PATCH_CAVE_BEGIN;
	size_t cave_words = 0;
 size_t tail_words = 0, guard_words = 0;

	check(writes != NULL && count > 0, "a rate has no writes", fps, (unsigned)count);
	if (!writes)
		return;
	/* The rates above the console's own have code of the patch's. */
	for (i = 0; i < count; i++)
	{
		if (writes[i].address < LRPS2_PATCH_CAVE_END)
			break;
	}
	check((i < count) == (has_code != 0), "the patch's code where there is nothing to run it, or none where there is", fps, (unsigned)count);
	for (i = 0; i < count; i++)
	{
		const uint32_t a = writes[i].address;
		check(!(a & 3), "write not on a word", a, fps);
		check((a >= LRPS2_PATCH_CAVE_BEGIN && a < LRPS2_PATCH_CAVE_END) || (a >= EXE_BEGIN && a < EXE_END),
				"write outside the patch's memory and the executable", a, fps);
		for (k = 0; k < i; k++)
			check(writes[k].address != a, "address written twice", a, fps);
		if (a >= LRPS2_PATCH_CAVE_BEGIN && a < LRPS2_PATCH_CAVE_END)
		{
   if ((fps == 90 || fps == 120) && a >= 0xFEC00u && a < 0xFECF0u) { guard_words++; continue; }
   if (a >= 0xFFF40u && a < 0xFFFB0u) { tail_words++; continue; }
			cave_words++;
			if (a + 4 > cave_end)
				cave_end = a + 4;
			if (a < cave_begin)
				cave_begin = a;
		}
	}
	/* The main payload is contiguous. The separately owned input-tail
  * wrapper has ten unique aligned words; the Korean input and camera code has 28. */
 /* Korea also owns five 12-word DMA guards outside the main image. */
 check(guard_words == (tail_words == 28u ? 60u : 0u),
       "wrong Korean DMA guard extent", (unsigned)guard_words, fps);
 check(!tail_words || tail_words == 10u || tail_words == 17u || tail_words == 28u,
       "input-tail wrapper has a hole", (unsigned)tail_words, fps);
	check(!cave_words || cave_end - cave_begin == cave_words * 4, "the patch's code has a hole", cave_end, (unsigned)cave_words);
	for (i = 0; i < count; i++)
	{
		const uint32_t a      = writes[i].address;
		const uint32_t target = jump_target(a, writes[i].value);
		if (!target)
			continue;
		if (a >= EXE_BEGIN && cave_words)
			check((a==0x3581CCu && target==0x358310u) || (target >= cave_begin && target < cave_end) || (guard_words == 60u && target >= 0xFEC00u && target < 0xFECF0u) || (tail_words && target >= 0xFFF40u && target < 0xFFF40u + 4u*tail_words), "a patched place jumps outside the patch's code", a, target);
		else if (a >= EXE_BEGIN)
			check(target >= EXE_BEGIN && target < EXE_END, "one of the game's own words jumps out of the game", a, target);
		else
			check((target >= cave_begin && target < cave_end) || (guard_words == 60u && target >= 0xFEC00u && target < 0xFECF0u) || (tail_words && target >= 0xFFF40u && target < 0xFFF40u + 4u*tail_words) || (target >= EXE_BEGIN && target < EXE_END),
					"the patch's code jumps nowhere", a, target);
	}
}

static uint32_t word_at(const lrps2_patch_write_t *w, size_t n, uint32_t a)
{
	size_t i;
	for (i = 0; i < n; i++)
		if (w[i].address == a)
			return w[i].value;
	return 0;
}

static void check_pose(const lrps2_patch_write_t *w, size_t n, unsigned fps)
{
	size_t i;
	if (fps < 90)
	{
		check(!has_address(w, n, TTT_POSE_ENTRY), "pose helper active at retail rate", fps, 0);
		return;
	}
	check(TTT_POSE_STATE_END <= 0xFE000u, "pose cache overlaps code optimization", TTT_POSE_STATE_END, 0);
	check(word_at(w, n, 0x357808u) == TTT_POSE_ENTRY_CALL, "missing pose entry", fps, 0);
	check(word_at(w, n, 0xF84D8u) == TTT_POSE_POST_JUMP
			&& word_at(w, n, 0xF8D80u) == TTT_POSE_POST_JUMP, "missing pose post hook", fps, 0);
	check(word_at(w, n, 0xFA128u) == TTT_POSE_RESTORE_JUMP
			&& word_at(w, n, 0xFA12Cu) == 0, "missing fenced pose restore", fps, 0);
	check(word_at(w, n, 0xFA3C4u) == 0x80000228u &&
      word_at(w, n, 0xFA3D4u) == 0x80000220u &&
      word_at(w, n, 0xF8B74u) == 0x3454C200u &&
      word_at(w, n, 0xF8BE4u) == 0x3631DFF9u &&
      word_at(w, n, 0xF949Cu) == 0x3442DFF9u &&
      word_at(w, n, 0xFA100u) == 0x3442C201u,
      "palette snapshots and log overlap reserved affine storage", 0, 0);
	check(word_at(w, n, 0xF8424u) == 0x3C040009u
			&& word_at(w, n, 0xF9D9Cu) == 0x3C040009u
			&& word_at(w, n, 0xF9F5Cu) == 0x3C040009u, "pose snapshot version not reset", fps, 0);
	for (i = 0; i < n; i++)
		check(w[i].address < TTT_POSE_CODE_END || w[i].address >= TTT_POSE_STATE_END,
				"constant patch overwrites mutable pose state", w[i].address, fps);
	check(word_at(w, n, TTT_POSE_ENTRY + 4u) == 0xFFA40010u, "EE64 ABI save became an O32 macro", fps, 0);
}

static void check_display_policy(void)
{
	static const char* values[] = {"OFF", "AUTO", "AUTO (MAX)", "AUTO (MAX FX)"};
	int mode, hint, verified, renderer;

	/* Requests are configuration; only the paused boot owner may latch them.
	 * A later configuration change must not change an allocated GS domain. */
	check(!lrps2_patch_manager_display_requested() && !lrps2_patch_manager_display_hint()
		&& !lrps2_patch_manager_display_active(), "unconfigured display is off", 0, 0);
	for (mode = -1; mode <= 4; mode++)
	{
		lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO_MAX);
		lrps2_patch_manager_display_request(mode, -7);
		check(lrps2_patch_manager_display_requested() == (mode >= 0 && mode <= 3 ? mode : 0),
			"request validates mode", (unsigned)mode, 0);
		check(lrps2_patch_manager_display_hint() == 1, "hint normalizes true", (unsigned)mode, 0);
		check(lrps2_patch_manager_display_active() == LRPS2_PATCH_DISPLAY_AUTO_MAX,
			"request preserves boot latch", (unsigned)mode, 0);
		lrps2_patch_manager_display_latch(mode);
		check(lrps2_patch_manager_display_active() == (mode >= 0 && mode <= 3 ? mode : 0),
			"latch validates mode", (unsigned)mode, 0);
	}
	lrps2_patch_manager_display_request(LRPS2_PATCH_DISPLAY_AUTO, 0);
	check(!lrps2_patch_manager_display_hint(), "hint disabled", 0, 0);
	lrps2_patch_manager_display_latch(0);
	lrps2_patch_manager_display_request(0, 0);
	check(LRPS2_PATCH_DISPLAY_DEFAULT == LRPS2_PATCH_DISPLAY_AUTO, "display default", 0, 0);
	check(lrps2_patch_manager_display_mode(NULL) == 0, "missing display value off", 0, 0);
	check(lrps2_patch_manager_display_mode("Auto") == 0, "unknown display value off", 0, 0);
	check(lrps2_patch_manager_display_mode("ON (MAX)") == 0, "obsolete display value off", 0, 0);
	for (mode = 0; mode < 4; mode++)
	{
		check(lrps2_patch_manager_display_mode(values[mode]) == mode, "display values", (unsigned)mode, 0);
		for (hint = 0; hint < 2; hint++)
			for (verified = 0; verified < 2; verified++)
				for (renderer = 0; renderer < 2; renderer++)
					check(lrps2_patch_manager_display_select(mode, hint, verified, renderer) ==
						(hint && verified && renderer ? mode : 0), "display activation gates", (unsigned)mode, 0);
	}
	check(lrps2_patch_manager_display_select(-1, 1, 1, 1) == 0, "negative display mode off", 0, 0);
	check(lrps2_patch_manager_display_select(4, 1, 1, 1) == 0, "unknown display mode off", 0, 0);
}

static void check_display_tables(void)
{
	const int usa = lrps2_patch_manager_find("SLUS-20001", 0x67454C1Eu);
	const lrps2_patch_write_t *boot, *periodic, *fps;
	size_t n, pn, fn, i, j;
	int mode, index;
	unsigned rate;
	for (index = -1; index < (int)lrps2_patch_manager_games() + 1; index++)
		for (mode = -1; mode < 5; mode++)
		{
			const int enabled = index == usa && mode >= 1 && mode <= 3;
			boot = lrps2_patch_manager_display_boot(index, mode, &n);
			periodic = lrps2_patch_manager_display_periodic(index, mode, &pn);
			check((boot != NULL) == enabled && (n != 0) == enabled, "display boot gate", (unsigned)index, (unsigned)mode);
			check((periodic != NULL) == enabled && (pn != 0) == enabled, "display periodic gate", (unsigned)index, (unsigned)mode);
			if (!enabled)
				continue;
			check(pn == 16, "empty copy descriptor count", (unsigned)pn, 0);
			check(word_at(boot, n, 0x39894Cu) == 0x282Du && word_at(boot, n, 0x398954u) == 0x2406001Au,
				"true progressive VESA setup", (unsigned)mode, 0);
			check(word_at(boot, n, 0x50D010u) == (mode == 1 ? 0x3A000200u : 0x31000200u),
				"upper-bank depth format", (unsigned)mode, 0);
			check(!has_address(boot, n, 0x398AD8u) && !has_address(boot, n, 0x50D0C0u),
				"display changes colour/high-byte HUD storage", (unsigned)mode, 0);
			check(word_at(periodic, pn, 0xFDDC0u) == 0x8000u && word_at(periodic, pn, 0x518B34u) == 0xFDDC0u,
				"copy handshake packet", (unsigned)mode, 0);
			for (i = 0; i < n; i++)
			{
				const uint32_t a = boot[i].address;
				check(!(a & 3) && ((a >= 0xFDD00u && a < 0xFDDC0u) || (a >= 0xFDDD0u && a < 0xFDE80u) || (a >= EXE_BEGIN && a < EXE_END)),
					"display write outside owned memory", a, (unsigned)mode);
				for (j = 0; j < i; j++)
					check(a != boot[j].address, "duplicate display write", a, (unsigned)mode);
				for (j = 0; j < pn; j++)
					check(a != periodic[j].address, "display boot overlaps mutable copy descriptors", a, (unsigned)mode);
			}
			check(TTT_POSE_STATE_END <= 0xFDD00u && 0xFDE80u <= 0xFE000u, "display cave overlaps pose/native code", 0, 0);
			if (mode >= 2)
			{
				check(word_at(boot, n, 0xFDD04u) == 0x3442E8FFu && word_at(boot, n, 0xFDD24u) == 0x356BE800u,
					"cutoff and fixed effect depth use different fractional boundaries", (unsigned)mode, 0);
				for (i = 0; i < 6; i++)
				{
					const uint32_t stub = 0xFDD00u + (uint32_t)i * 32u;
					const uint32_t back = jump_target(stub + 12u, word_at(boot, n, stub + 12u));
					check(back >= EXE_BEGIN && back < EXE_END && has_address(boot, n, back - 8u),
						"effect trampoline return outside patched pair", stub, back);
				}
			}
			check(has_address(boot, n, 0x46B1A0u) == (mode == 3), "shadow changes only MAX FX", (unsigned)mode, 0);
			if (mode == 3)
				check(word_at(boot, n, 0x46B1A0u) == 0x0A0800D2u && word_at(boot, n, 0x356C38u) == 0x34E71A40u,
					"shadow target/sample addresses disagree", 0, 0);
		}
	for (mode = 0; mode <= 3; mode++)
	{
		check(lrps2_patch_manager_display_hz(mode, 0) == (mode ? 60u : 0u), "default display cadence/AV mismatch", (unsigned)mode, 0);
		for (rate = 60; rate <= 120; rate += 30)
			check(lrps2_patch_manager_display_hz(mode, rate) == rate, "display changes explicit FPS cadence", (unsigned)mode, rate);
	}
	for (rate = 60; rate <= 120; rate += 30)
	{
		fps = lrps2_patch_manager_fps_unlock(usa, rate, &fn);
		for (i = 0; i < fn; i++)
			for (mode = 0; mode <= 3; mode++)
			{
				const uint32_t a = fps[i].address;
				const uint32_t expected = mode && a == 0x39E294u ? 0x8E020018u : mode && a == 0x39E298u ? 0 : fps[i].value;
				check(lrps2_patch_manager_display_fps_word(mode, a, fps[i].value) == expected,
					"display/FPS composition changes unrelated words", a, rate);
			}
	}
}

static void check_display_overlay_collisions(void)
{
	static const unsigned rates[] = {0, 60, 90, 120};
	const int index = lrps2_patch_manager_find("SLUS-20001", 0x67454C1Eu);
	const lrps2_patch_write_t *boot, *other;
	size_t n, count, i, j, r;
	int mode, enabled;
	for (mode = 1; mode <= 3; mode++)
	{
		boot = lrps2_patch_manager_display_boot(index, mode, &n);
		for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
		{
			other = lrps2_patch_manager_fps_unlock(index, rates[r], &count);
			for (i = 0; i < count; i++)
				for (j = 0; j < n; j++)
					if (other[i].address == boot[j].address)
						check(lrps2_patch_manager_display_fps_word(mode, other[i].address, other[i].value) == boot[j].value,
							"FPS patch overwrites display/movie setup", other[i].address, rates[r]);
		}
		for (enabled = 0; enabled < 2; enabled++)
		{
			other = lrps2_patch_manager_graphics(index, enabled, &count);
			for (i = 0; i < count; i++)
				for (j = 0; j < n; j++)
					if (other[i].address == boot[j].address)
						check(other[i].value == boot[j].value,
							"Code Optimizations overwrites display setup", other[i].address, (unsigned)enabled);
		}
	}
}

int main(void)
{
	size_t g;
	size_t count;

	check_display_policy();
	check_display_tables();
	check_display_overlay_collisions();
	check(lrps2_patch_manager_fps("60") == 60 && lrps2_patch_manager_fps("90") == 90
			&& lrps2_patch_manager_fps("120") == 120, "a rate's value is not read", 0, 0);
	check(!lrps2_patch_manager_fps(NULL) && !lrps2_patch_manager_fps("disabled")
			&& !lrps2_patch_manager_fps("144") && !lrps2_patch_manager_fps(""), "a value that is no rate is read as one", 0, 0);
	check(!lrps2_patch_manager_vblank_hz(0) && !lrps2_patch_manager_vblank_hz(75), "a vertical blank for no rate", 0, 0);
	check(lrps2_patch_manager_vblank_hz(60) == 60 && lrps2_patch_manager_vblank_hz(90) == 90
			&& lrps2_patch_manager_vblank_hz(120) == 120, "the vertical blank is not at the rate", 0, 0);
	/* A tick in less time needs no slower an EE, and the console's own
	 * rates none faster. */
	for (g = 0; g < lrps2_patch_manager_games(); g++)
	{
		const int title = lrps2_patch_manager_title((int)g);
		check(!lrps2_patch_manager_ee_cycle_rate(title, 0) && !lrps2_patch_manager_ee_cycle_rate(title, 60),
				"a faster EE at the console's rate", (unsigned)g, 0);
		check(!lrps2_patch_manager_ee_cycle_rate_for_game((int)g, 0),
				"disabled FPS changes the EE clock", (unsigned)g, 0);
		check(lrps2_patch_manager_ee_cycle_rate_for_game((int)g, 60) ==
				(lrps2_patch_manager_native_fps((int)g) == 50 ? 1 : 0),
				"PAL 60 does not meet its shorter EE budget", (unsigned)g, 0);
		check(lrps2_patch_manager_ee_cycle_rate(title, 90) > 0
				&& lrps2_patch_manager_ee_cycle_rate(title, 120) >= lrps2_patch_manager_ee_cycle_rate(title, 90),
				"the EE is not faster for a higher rate", (unsigned)g, 0);
	}
	check(!lrps2_patch_manager_ee_cycle_rate_for_game(-1, 60),
			"unknown game changes the EE clock", 0, 0);

	check(lrps2_patch_manager_games() > 0, "no discs", 0, 0);
	check(lrps2_patch_manager_find(NULL, 0) < 0 && lrps2_patch_manager_find("", 0) < 0
			&& lrps2_patch_manager_find("XXXX-00000", 0x12345678u) < 0, "a disc without patches is found", 0, 0);
	check(!lrps2_patch_manager_game(lrps2_patch_manager_games(), NULL), "a disc past the last", 0, 0);
	check(!lrps2_patch_manager_fps_unlock(-1, 120, &count) && !count, "writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_fps_unlock(-1, 0, &count) && !count, "writes for no disc with the option off", 0, (unsigned)count);
	check(!lrps2_patch_manager_graphics(-1, 1, &count) && !count, "graphics writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_aa1_enabled(1, 0), "graphics must not enable AA1", 0, 0);
    check(!lrps2_patch_manager_aa1_enabled(0, 0) && !lrps2_patch_manager_aa1_enabled(1, 1) &&
        !lrps2_patch_manager_aa1_enabled(0, 1), "AA1 central enable policy", 0, 0);
    check(!lrps2_patch_manager_aa1(-1, 1, 0, &count) && !count, "AA1 writes for no disc", 0, 0);
	check(!lrps2_patch_manager_interlace(-1, 0, &count) && !count, "interlace writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_widescreen(-1, 1, &count) && !count, "widescreen writes for no disc", 0, (unsigned)count);
	check(lrps2_patch_manager_title(-1) < 0 && lrps2_patch_manager_title((int)lrps2_patch_manager_games()) < 0, "a game for no disc", 0, 0);

	for (g = 0; g < lrps2_patch_manager_games(); g++)
	{
		uint32_t crc         = 0;
		const char *serial   = lrps2_patch_manager_game(g, &crc);
		size_t n0 = 0, n60 = 0, n90 = 0, n120 = 0, i;
		const lrps2_patch_write_t *w0, *w60, *w90, *w120;
        int pal = crc == 0x0DD8941Cu || crc == 0xD07E8F35u;

		check(serial != NULL, "a disc without a serial", (unsigned)g, 0);
		if (!serial)
			continue;
		check(lrps2_patch_manager_find(serial, crc) == (int)g, "a disc is not found by its serial and CRC", (unsigned)g, crc);
		check(lrps2_patch_manager_title((int)g) >= 0, "a disc of no game", (unsigned)g, 0);
		/* Another pressing has other code at the patched places. */
		check(lrps2_patch_manager_find(serial, crc ^ 1u) < 0, "a disc is found with another CRC", (unsigned)g, crc);

		check(!lrps2_patch_manager_fps_unlock((int)g, 144, &count) && !count, "writes for a rate there is none for", (unsigned)g, (unsigned)count);
		w0   = lrps2_patch_manager_fps_unlock((int)g, 0, &n0);
		w60  = lrps2_patch_manager_fps_unlock((int)g, 60, &n60);
		w90  = lrps2_patch_manager_fps_unlock((int)g, 90, &n90);
		w120 = lrps2_patch_manager_fps_unlock((int)g, 120, &n120);
  if(crc==0x40DA9BB8u || crc==0x844B58EEu)
  {
   /* These revisions use the typed owner-checked bootstrap, never PNACH. */
   check(!w0 && !w60 && !w90 && !w120 && !n0 && !n60 && !n90 && !n120,"typed early FPS emitted unowned PNACH writes",crc,0);
  }
  else {
		check_list(w0, n0, 0, 0);
		check_list(w60, n60, 60, pal || lrps2_patch_manager_native_fps((int)g) == 50);
		if (lrps2_patch_manager_title((int)g) == LRPS2_PATCH_TITLE_RIDGE_RACER_V && lrps2_patch_manager_native_fps((int)g) == 50)
		{
			check(!w90 && !n90 && !w120 && !n120, "unsupported PAL rates", (unsigned)n90, (unsigned)n120);
			for (i = 0; i < n60; i++)
				if (w60[i].address >= EXE_BEGIN)
					check(has_address(w0, n0, w60[i].address), "PAL hook has no OFF restoration", w60[i].address, 0);
			continue;
		}
		check_list(w90, n90, 90, 1);
		check_list(w120, n120, 120, 1);
  }
		if (!w0 || !w60 || !w90 || !w120)
			continue;
		/* Off and at the console's own rate nothing of the patch's code
		 * is there, and every place of the game a higher rate patches is
		 * written: a state made at a higher rate is taken back. */
		if (!pal) check(n0 == n60, "off and the console's rate differ in size", (unsigned)n0, (unsigned)n60);
		for (i = 0; !pal && i < n0 && i < n60; i++)
		{
			check(w0[i].address >= EXE_BEGIN && w60[i].address >= EXE_BEGIN, "the patch's code with nothing to run it", w0[i].address, w60[i].address);
			check(w0[i].address == w60[i].address, "off and the console's rate write different places", w0[i].address, w60[i].address);
		}
		for (i = 0; i < n120; i++)
		{
			if (w120[i].address >= EXE_BEGIN)
				check(has_address(w0, n0, w120[i].address), "a patched place is not taken back when off", w120[i].address, 0);
		}
		/* The options below are a game's own: one it has not has no
		 * writes either way. */
		/* Graphics Enhancements: its own code apart from the rates', and
		 * every place it patches taken back when it is off. */
		{
			size_t ng0 = 0, ng1 = 0, k;
			const lrps2_patch_write_t *g0 = lrps2_patch_manager_graphics((int)g, 0, &ng0);
			const lrps2_patch_write_t *g1 = lrps2_patch_manager_title((int)g) == LRPS2_PATCH_TITLE_RIDGE_RACER_V ?
    lrps2_patch_manager_rr5_graphics((int)g, 1, 1, 1, &ng1) :
    lrps2_patch_manager_graphics((int)g, 1, &ng1);
			check((g0 != NULL) == (g1 != NULL) && (ng0 != 0) == (ng1 != 0), "graphics writes one way only", (unsigned)ng0, (unsigned)ng1);
			if (g0 || g1)
			{
				check_list(g0, ng0, 0, 0);
				check_list(g1, ng1, 1, crc!=0xD73A8856u && crc!=0x40DA9BB8u && crc!=0x844B58EEu);
			}
			if (lrps2_patch_manager_title((int)g) == LRPS2_PATCH_TITLE_RIDGE_RACER_V)
			{
				uint64_t intro0, intro1, mesh0, mesh1;
                size_t na0 = 0, na1 = 0, suppressed_count = 0, j;
                const lrps2_patch_write_t *a0 = lrps2_patch_manager_aa1((int)g, 0, 0, &na0);
                const lrps2_patch_write_t *a1 = lrps2_patch_manager_aa1((int)g, 1, 0, &na1);
                const lrps2_patch_write_t *suppressed = lrps2_patch_manager_aa1((int)g, 1, 1, &suppressed_count);
                check(a0 && a1 && na0 == na1 && na0 == suppressed_count,
                    "AA1 group has a matching restoration list", (unsigned)na0, (unsigned)na1);
                check(suppressed == a0, "AA1 suppression selects original words", 0, 0);
                check_list(a0, na0, 0, 0);
                check_list(a1, na1, 0, 0);
                for (j = 0; j < na1; j++)
                {
                    check(!has_address(g1, ng1, a1[j].address), "AA1 writes mixed into graphics group", a1[j].address, 0);
                    check(!has_address(g0, ng0, a0[j].address), "AA1 restoration mixed into graphics group", a0[j].address, 0);
                }
				check(na0 >= 2 && na1 >= 2, "character AA1 has both builders", (unsigned)na0, (unsigned)na1);
				check(a0[0].address == a1[0].address && a0[1].address == a1[1].address,
					"character AA1 restores its own builders", a0[0].address, a1[0].address);
				check(a0[0].value == 0x3c02303eu && a1[0].value == 0x3c02303eu,
					"intro GIF builder opcode fingerprint", a0[0].value, a1[0].value);
				check(a0[1].value == 0x3405c6f9u && a1[1].value == 0x3405c6f9u,
					"menu GIF builder opcode fingerprint", a0[1].value, a1[1].value);
				/* Execute both builder compositions: all settings retain native tags. */
				intro0 = ((uint64_t)(a0[0].value & 65535u) << 48) | ((uint64_t)0xc000 << 32);
				intro1 = ((uint64_t)(a1[0].value & 65535u) << 48) | ((uint64_t)0xc000 << 32);
				mesh0 = (uint64_t)(a0[1].value & 65535u) << 46;
				mesh1 = (uint64_t)(a1[1].value & 65535u) << 46;
				check(intro0 == intro1, "intro always retains native AA1", 0, 0);
				check(mesh0 == mesh1, "menu always retains native AA1", 0, 0);
				check(!(intro0 & ((uint64_t)1 << 54)) && !(mesh0 & ((uint64_t)1 << 54)),
					"original character tags have AA1 off", 0, 0);
			}
			for (i = 0; g0 && g1 && i < ng1; i++)
			{
				if (g1[i].address >= EXE_BEGIN)
					check(has_address(g0, ng0, g1[i].address), "a place of the graphics patch is not taken back when off", g1[i].address, 0);
				for (k = 0; k < n120; k++)
					check(g1[i].address != w120[k].address, "the two options write one address", g1[i].address, 0);
			}
		}
		/* Interlaced Output: one routine in every mode, in the same
		 * places with a word of its own for each, and none of them
		 * another option's. */
		{
			size_t ni[3] = {0, 0, 0}, k, m;
			const lrps2_patch_write_t *il[3];
			for (m = 0; m < 3; m++)
				il[m] = lrps2_patch_manager_interlace((int)g, (int)m, &ni[m]);
			check((il[0] != NULL) == (il[1] != NULL) && (il[0] != NULL) == (il[2] != NULL)
					&& ni[0] == ni[1] && ni[0] == ni[2], "the interlace lists differ in size", (unsigned)ni[0], (unsigned)ni[1]);
			for (m = 0; il[0] && il[1] && il[2] && m < 3; m++)
			{
				const lrps2_patch_write_t *o = il[(m + 1) % 3];
				size_t differ = 0;
				check_list(il[m], ni[m], 0, 1);
				for (i = 0; i < ni[m]; i++)
				{
					check(il[m][i].address == o[i].address, "the interlace lists patch different places", il[m][i].address, o[i].address);
					if (il[m][i].value != o[i].value)
						differ++;
					for (k = 0; k < n120; k++)
						check(il[m][i].address != w120[k].address, "the two options write one address", il[m][i].address, 0);
				}
				check(differ != 0, "two interlace modes are the same", (unsigned)m, (unsigned)ni[m]);
			}
		}
		/* Widescreen: its own code apart from the other options', every
		 * place it patches taken back when it is off, and two factors
		 * after the code that multiply to one for each aspect. */
		{
			size_t nw0 = 0, nw1 = 0, k;
			unsigned aspect;
			uint32_t last = 0;
			lrps2_patch_write_t factors[2];
			const lrps2_patch_write_t *x0 = lrps2_patch_manager_widescreen((int)g, 0, &nw0);
			const lrps2_patch_write_t *x1 = lrps2_patch_manager_widescreen((int)g, 1, &nw1);
			size_t ng1 = 0;
			const lrps2_patch_write_t *g1 = lrps2_patch_manager_title((int)g) == LRPS2_PATCH_TITLE_RIDGE_RACER_V ?
    lrps2_patch_manager_rr5_graphics((int)g, 1, 1, 1, &ng1) :
    lrps2_patch_manager_graphics((int)g, 1, &ng1);
			check((x0 != NULL) == (x1 != NULL) && (nw0 != 0) == (nw1 != 0), "widescreen writes one way only", (unsigned)nw0, (unsigned)nw1);
			if (x0 || x1)
			{
				check_list(x0, nw0, 0, 0);
				check_list(x1, nw1, 1, 1);
			}
			for (i = 0; x0 && x1 && i < nw1; i++)
			{
				if (x1[i].address >= EXE_BEGIN)
					check(has_address(x0, nw0, x1[i].address), "a place of the widescreen patch is not taken back when off", x1[i].address, 0);
				else if (x1[i].address > last)
					last = x1[i].address;
				for (k = 0; k < n120; k++)
					check(x1[i].address != w120[k].address, "the two options write one address", x1[i].address, 0);
				for (k = 0; g1 && k < ng1; k++)
					check(x1[i].address != g1[k].address, "the two options write one address", x1[i].address, 0);
			}
			check(!lrps2_patch_manager_widescreen_factors((int)g, 0, factors)
					&& !lrps2_patch_manager_widescreen_factors((int)g, 5, factors), "factors for no aspect", (unsigned)g, 0);
			for (aspect = 1; aspect <= 4; aspect++)
			{
				float distance, height;
				if (!x1)
				{
					check(!lrps2_patch_manager_widescreen_factors((int)g, aspect, factors), "factors without the option", (unsigned)g, aspect);
					continue;
				}
				check(lrps2_patch_manager_widescreen_factors((int)g, aspect, factors) == 2, "no factors for an aspect", (unsigned)g, aspect);
				check(factors[0].address == last + 4 && factors[1].address == last + 8, "the factors are not after the code", factors[0].address, last);
				memcpy(&distance, &factors[0].value, sizeof(distance));
				memcpy(&height, &factors[1].value, sizeof(height));
				check(distance > 0.3f && distance < 1.0f && distance * height > 0.9999f && distance * height < 1.0001f,
						"the factors of an aspect do not undo each other", factors[0].value, factors[1].value);
			}
		}
		if (crc == 0x67454C1Eu) /* USA 1.00 is covered by usa1features. */
		{
			check_pose(w0, n0, 0);
			check_pose(w60, n60, 60);
			check_pose(w90, n90, 90);
			check_pose(w120, n120, 120);
		}
		/* The two higher rates patch the same places. */
		check(n90 == n120, "the higher rates differ in size", (unsigned)n90, (unsigned)n120);
		for (i = 0; i < n90 && i < n120; i++)
			check(w90[i].address == w120[i].address, "the higher rates patch different places", w90[i].address, w120[i].address);
	}

	failures += check_ttt_floor();
	failures += check_ttt_camera();
	failures += check_rr5_display();
	failures += check_rr5_options();
	failures += check_pal_fps();
	if (failures)
	{
		printf("patchmanager: %d failure(s)\n", failures);
		return 1;
	}
	printf("patchmanager: ok, %u disc(s)\n", (unsigned)lrps2_patch_manager_games());
	return 0;
}
