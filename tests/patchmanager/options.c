/* Exercise the actual frontend option registration, not a second schema. */
#include <stdio.h>
#define HAVE_NO_LANGEXTRA
/* Existing user-facing help strings exceed C90's minimum supported length. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wc99-extensions" /* Third-party libretro bool ABI. */
#endif
#include "../../libretro/libretro_core_options.h"

static const struct retro_core_option_v2_definition *registered;

static bool options_environment(unsigned cmd, void *data)
{
	if (cmd == RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION)
	{
		*(unsigned *)data = 2;
		return true;
	}
	if (cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2)
	{
		registered = ((struct retro_core_options_v2 *)data)->definitions;
		return true;
	}
	return false;
}

int check_rr5_options(void)
{
	const struct retro_core_option_v2_definition *p;
	const struct retro_core_option_v2_definition *rr5 = NULL;
	const struct retro_core_option_v2_definition *ttt = NULL;
	const struct retro_core_option_v2_definition *hint = NULL;
 const struct retro_core_option_v2_definition *distance = NULL;
 const struct retro_core_option_v2_definition *graphics = NULL;
	bool categories = false;
	int failed = 0;
	libretro_set_core_options(options_environment, &categories);
	if (!registered || !categories)
		return 1;
	for (p = registered; p->key; p++)
	{
		if (!strcmp(p->key, "pcsx2_patch_rr5_progressive_output")) failed++;
		if (!strcmp(p->key, "pcsx2_patch_rr5_display")) rr5 = p;
		if (!strcmp(p->key, "pcsx2_patch_ttt_display_enhancements")) ttt = p;
		if (!strcmp(p->key, "pcsx2_display_output_hint")) hint = p;
  if (!strcmp(p->key, "pcsx2_patch_rr5_graphics")) graphics = p;
  if (!strcmp(p->key, "pcsx2_patch_rr5_draw_distance")) distance = p;
	}
	if (!rr5 || !ttt || !hint || !distance || !graphics)
		return failed + 1;
 if (distance != graphics + 1) failed++;
 if (strcmp(distance->desc_categorized,"Draw Distance Enhancements") ||
  strcmp(distance->default_value,"disabled") ||
  strcmp(distance->values[0].value,"disabled") || strcmp(distance->values[0].label,"OFF") ||
  strcmp(distance->values[1].value,"enabled") || strcmp(distance->values[1].label,"ON") ||
  distance->values[2].value) failed++;
	if (strcmp(rr5->desc_categorized, ttt->desc_categorized)) failed++;
	if (strcmp(rr5->default_value, ttt->default_value)) failed++;
	if (strcmp(rr5->values[0].value, "AUTO") ||
		strcmp(rr5->values[1].value, "AUTO (MAX)") ||
		strcmp(rr5->values[2].value, "OFF") || rr5->values[3].value) failed++;
	if (strcmp(hint->values[0].value, "Stock") ||
		strcmp(hint->values[1].value, "Progressive (Cable)") ||
		strcmp(hint->values[2].value, "Progressive (VESA)")) failed++;
	if (failed) printf("RR5 shared display options: %d failures\n", failed);
	return failed;
}

#pragma GCC diagnostic pop
