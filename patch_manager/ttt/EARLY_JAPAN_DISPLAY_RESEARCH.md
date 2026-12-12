# Early Japanese native progressive baseline

SLPS-20015 revisions CRC 40DA9BB8 (v1.20) and 844B58EE (v2.00) have a
224-row field renderer and distinct draw-list/SDK ABIs. This port produces
native 640x480 progressive geometry with both VESA and Cable/DTV output.
It retains the original vertical detail and the presentation border; it
does not scale a completed 224-row picture. All enabled Display tiers select
this coherent AUTO baseline. MAX depth and MAX FX shadow upgrades are not
implemented for these two profiles.

The main projection builder uses a one-half vertical scale in the original
field renderer. Changing that input to one doubles its vertical focal term
from 384.375 to 768.75. Main draw packets use XYOFFSET 0x7100, SCISSOR 479,
a shared colour target at page zero, and Z16S depth in the existing extended
GS bank at page 512. The 256-square fighter shadow target at page 240 and
its sampler remain unchanged. Eight independently identified packed clear
rectangles must cover 0x7100..0x8F00 as well as the A+D state. Updating only
the state leaves old pixels above and below the former field rectangle.

Both floating floor clipping and its separate integer clamp pairs need the
expanded vertical interval. The latter use early-build registers/control
flow: 400974/400980 and 400A08/400A14, not a blind relocation of later code.
Keeping their original 1936..2160 limits produces a black fighter-shadow
receiver rectangle even though the caster texture and sampler are valid.
The progressive limits are 1808..2288. Billboard bounds are updated too.

The older SDK display builder accepts only NTSC/PAL modes. Its audited
builder path now describes the native progressive output. A movie helper
assumes SyncV's result will alternate fields, although non-interlaced SyncV
returns one. Retain its single SyncV wait and remove the repeat-on-field-one
branch. The movie callback uses the low bit of its existing VBlank counter
for alternating movie-buffer ownership. The SDK wait itself and its INTC
poll are unchanged; no interrupt-disabling or polling workaround is shipped.

The bounded in-place UI converter lives at F0000..F07FF with mode word FDE88.
Each build is independently assembled for its scalar/direct-context tails,
head pointers and 64-byte context prologue. Field Y and SCISSOR convert
separately; ALPHA and unrelated A+D registers are preserved. Black and white
fade sources cover the complete progressive output. No host pixel copy,
allocation, lock, shader pass or pipeline is introduced.

The generator stores explicit per-build original/target words and verifies
both retail ELF hashes, all original guards and each assembled UI image.
Boot preflights every original site and the complete unoccupied helper
arena as one owner; a partial/occupied/mixed installation changes no words.
Saved-state resume requires the exact immutable installation for its current
revision and output mode. Prototype and opposite-mode states are not migrated.

Validation includes both cold VESA/Cable boots, character selection, movies,
combat and fighter shadows; actual guest hook execution tests all packed
and reglist vertex types, field/scissor/fade transforms, blend preservation,
malformed bounds, register/stack ABI and guarded boot/resume. Validation is
bounded to tested sequences, not every stage, ending or combination of mods.
