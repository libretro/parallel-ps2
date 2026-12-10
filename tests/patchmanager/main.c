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
			cave_words++;
			if (a + 4 > cave_end)
				cave_end = a + 4;
			if (a < cave_begin)
				cave_begin = a;
		}
	}
	/* The patch's code is one run. */
	check(!cave_words || cave_end - cave_begin == cave_words * 4, "the patch's code has a hole", cave_end, (unsigned)cave_words);
	for (i = 0; i < count; i++)
	{
		const uint32_t a      = writes[i].address;
		const uint32_t target = jump_target(a, writes[i].value);
		if (!target)
			continue;
		if (a >= EXE_BEGIN && cave_words)
			check(target >= cave_begin && target < cave_end, "a patched place jumps outside the patch's code", a, target);
		else if (a >= EXE_BEGIN)
			check(target >= EXE_BEGIN && target < EXE_END, "one of the game's own words jumps out of the game", a, target);
		else
			check((target >= cave_begin && target < cave_end) || (target >= EXE_BEGIN && target < EXE_END),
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

int main(void)
{
	size_t g;
	size_t count;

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
		check(lrps2_patch_manager_ee_cycle_rate(title, 90) > 0
				&& lrps2_patch_manager_ee_cycle_rate(title, 120) >= lrps2_patch_manager_ee_cycle_rate(title, 90),
				"the EE is not faster for a higher rate", (unsigned)g, 0);
	}

	check(lrps2_patch_manager_games() > 0, "no discs", 0, 0);
	check(lrps2_patch_manager_find(NULL, 0) < 0 && lrps2_patch_manager_find("", 0) < 0
			&& lrps2_patch_manager_find("XXXX-00000", 0x12345678u) < 0, "a disc without patches is found", 0, 0);
	check(!lrps2_patch_manager_game(lrps2_patch_manager_games(), NULL), "a disc past the last", 0, 0);
	check(!lrps2_patch_manager_fps_unlock(-1, 120, &count) && !count, "writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_fps_unlock(-1, 0, &count) && !count, "writes for no disc with the option off", 0, (unsigned)count);
	check(!lrps2_patch_manager_graphics(-1, 1, &count) && !count, "graphics writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_interlace(-1, 0, &count) && !count, "interlace writes for no disc", 0, (unsigned)count);
	check(!lrps2_patch_manager_widescreen(-1, 1, &count) && !count, "widescreen writes for no disc", 0, (unsigned)count);
	check(lrps2_patch_manager_title(-1) < 0 && lrps2_patch_manager_title((int)lrps2_patch_manager_games()) < 0, "a game for no disc", 0, 0);

	for (g = 0; g < lrps2_patch_manager_games(); g++)
	{
		uint32_t crc         = 0;
		const char *serial   = lrps2_patch_manager_game(g, &crc);
		size_t n0 = 0, n60 = 0, n90 = 0, n120 = 0, i;
		const lrps2_patch_write_t *w0, *w60, *w90, *w120;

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
		check_list(w0, n0, 0, 0);
		check_list(w60, n60, 60, 0);
		check_list(w90, n90, 90, 1);
		check_list(w120, n120, 120, 1);
		if (!w0 || !w60 || !w90 || !w120)
			continue;
		/* Off and at the console's own rate nothing of the patch's code
		 * is there, and every place of the game a higher rate patches is
		 * written: a state made at a higher rate is taken back. */
		check(n0 == n60, "off and the console's rate differ in size", (unsigned)n0, (unsigned)n60);
		for (i = 0; i < n0 && i < n60; i++)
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
			const lrps2_patch_write_t *g1 = lrps2_patch_manager_graphics((int)g, 1, &ng1);
			check((g0 != NULL) == (g1 != NULL) && (ng0 != 0) == (ng1 != 0), "graphics writes one way only", (unsigned)ng0, (unsigned)ng1);
			if (g0 || g1)
			{
				check_list(g0, ng0, 0, 0);
				check_list(g1, ng1, 1, 1);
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
			const lrps2_patch_write_t *g1 = lrps2_patch_manager_graphics((int)g, 1, &ng1);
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
		if (lrps2_patch_manager_title((int)g) == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT)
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
	if (failures)
	{
		printf("patchmanager: %d failure(s)\n", failures);
		return 1;
	}
	printf("patchmanager: ok, %u disc(s)\n", (unsigned)lrps2_patch_manager_games());
	return 0;
}
