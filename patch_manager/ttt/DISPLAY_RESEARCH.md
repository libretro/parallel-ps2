# Tekken Tag Tournament Display Enhancements

Implemented display targets: USA SLUS-20001 CRCs `67454C1E` / `E84C9242`,
and European SCES-50001 CRCs `0DD8941C` / `D07E8F35`, with 111 verified
file-backed word fingerprints per code family. Japanese/Korean display
profiles remain unsupported. Details are in PAL_DISPLAY_RESEARCH.md and
USA1_DISPLAY_RESEARCH.md.
This is a game patch coupled to renderer support, rather than a frontend
deinterlacing switch.

## Option and lifecycle

Patch Manager / Display Enhancements offers:

| Value | Colour | Scene depth | Fighter shadow |
| --- | --- | --- | --- |
| AUTO (default) | PSMCT24 | PSMZ16S | Original 256x256 PSMCT16S |
| AUTO (MAX) | PSMCT24 | PSMZ24 | Original 256x256 PSMCT16S |
| AUTO (MAX FX) | PSMCT24 | PSMZ24 | 512x512 PSMCT16S |
| OFF | Original | Original | Original |

AUTO modes follow Display Output Hint at content load. Stock and OFF retain
four MiB and receive no display writes. Progressive (Cable) selects DTV 480p;
Progressive (VESA), the default, selects VESA1-A 640x480. Supported progressive
profiles allocate eight MiB before renderer construction and build a full
640x480 framebuffer. Unsupported images, renderers and external ELF overrides
retain the original path. Changing mode or hint requires restarting content.
The old USA and PAL serial-only hint patches are removed. Other games keep
their existing supported non-interlaced conversions.

Save-state extensions record the active display mode. A mismatched mode is
rejected before quiescing or changing emulated state. Older states are treated
as OFF; they cannot safely be imported into the expanded layout. Disc eject
and reinsertion of the original image work; changing images while an enhanced
session is active requires a restart. This prevents a second title inheriting
the expanded memory configuration or game-specific patch state.

## Original display and colour evidence

The initial Gfx_Init calls at 0x398940 request 640x224 display environments.
They do not describe the gameplay render viewport. Static scene templates at
0x518BF8/0x518C00/0x518C08 select FRAME 0x010A0000 (640-wide PSMCT24),
XYOFFSET Y=0x7200 and SCISSOR Y1=447: a 640x448 scene.

Gameplay traces and saved GS registers select ZBUF 0x3A0000D2: PSMZ16S,
page 210, depth writes enabled. Z24/Z32 writes also occur in setup passes
with depth writes masked; those do not establish gameplay depth precision.
The supplied document's US 512x448 and blanket Z24/Z32 description does not
match this verified executable and gameplay capture.

The old no-interlacing hint changes FFMD, display environment height and a
display base, but leaves INT=1. It is not a complete progressive conversion.
The enhancement sets INT=0, VESA mode 0x1A and a full 640x480 viewport.
Captured SMODE2 is 2 (INT=0, FFMD=1), with interlaced status false on both
supported renderers. Captured PMODE is 0x66: only RC2 is enabled. Both DISPLAY
registers decode to 640x480, without two-circuit deflicker blending.

All modes preserve PSMCT24. The game places PSMT4HL/PSMT4HH textures at block
0 and PSMT8H textures at block 0xA00, in framebuffer bytes PSMCT24 leaves
untouched. A PSMCT32 experiment visibly corrupted HUD/menu graphics: 35,118
RGB pixels differed in one 640x480 checkpoint while audio hashes agreed.
PSMCT24 already supplies 24-bit RGB. PSMCT32 adds stored alpha, not RGB
precision, and requires independently verified texture relocation.

DTHE and DIMX were zero in sampled scenes. This does not prove that no game
scene ever enables dithering. VESA does not require reducing main colour to
16 bits. MAX FX retains the shadow's original 16-bit format, avoiding an
unnecessary format/alpha change.

## Geometry, memory and effects

The full viewport changes XYOFFSET Y to 0x7100, SCISSOR Y1 to 479 and the ten
clear strips to 0x7100..0x8F00. The existing HUD receives a 16-pixel safe-area
offset; additional vertical scene area is rendered rather than stretching
448 rows. Eight proven CPU visibility/line-endpoint instructions are widened
to the same 480-row bounds. Fixed UI origins and unrelated identical literal
values are not blanket-replaced.

An empty EOP GIF packet replaces the old field-copy drawing payload. Its
setup and DMA completion handshake remain: removing the entire kick stalls
the game's render queue. Runtime copy descriptors remain periodic patches;
mutable scene/projection templates are patched at boot, not overwritten on
every vertical blank.

GS pages are 8192 bytes. The main 640x480 PSMCT24 target occupies pages
0..149 (24-bit colour uses 32-bit physical storage). Enhanced depth begins
at page 512: AUTO's swizzled Z16S footprint spans pages 512..591, while
MAX's Z24 spans 512..661. Pixel-by-pixel address tests establish these bounds;
width*height*bytes arithmetic alone underestimates the Z16S footprint.

MAX FX's 512x512 PSMCT16S shadow occupies pages 210..273, inside the retired
original Z16S allocation at 210..279. It does not consume spare-byte HUD
storage or overlap the main colour/depth targets. Texture setup, stride,
viewport and sampling dimensions change together. No general bloom or
specularity target is enlarged by this option.

MAX refines projection depth before integer conversion: zmax scales by 256,
matching projection/guard-band/reset scales compensate, and six effect
threshold/bias trampolines preserve the original effect comparisons. Merely
changing ZBUF or shifting an already quantized Z would not add precision.
A captured MAX fight has ZBUF 0x31000200, 241,040 non-clear stored depth
values above 65535, maximum 1,093,001, and all 256 lower-byte values.

Effect caves occupy 0xFDD00..0xFDDBF, followed by the empty packet at
0xFDDC0..0xFDDCF. Tests enforce separation from pose state and native render
code. FPS/native-render patch composition is checked for disabled/60/90/120
FPS and native optimizations both enabled and disabled.

GSdx support includes physical target bases beyond TEX0's fourteen-bit
address field, memory-aware swizzle/overlap/readback/invalidation and retained
lower-bank alias semantics. paraLLEl-GS receives the boot-selected allocation.
Simply doubling host storage without these address/cache changes is unsafe.

## Cadence, music and interpolation

Enhanced VESA uses exactly 60000, 90000 or 120000 mHz according to the FPS
option; FPS Unlock disabled also selects/reports 60. Frontend FPS reporting
and actual GS frequency agree. This is an emulated 90/120-Hz extension, not a
claim about original PS2 VESA timings. OFF and other video modes retain their
existing cadence. Existing movie software decode phases compose with the
progressive display path despite fixed physical FIELD.

All 24 mode/renderer/FPS combinations (three enhanced modes, two renderers,
disabled/60/90/120 FPS) passed 240 post-state-import callbacks with matching
cadence, expected audio frame counts and no duplicate callbacks. This is not
proof that every delivered image has different content.

The three USA movies are 640x448 MPEG-2. Sequence headers and PES timestamps
establish 30 FPS, with 2034/848/1350 timestamped pictures. Earlier four-MiB
progressive experiments played every movie through at 60/90/120, drained all
pictures and showed no accumulating callback-relative rate error. Those
experiments do not establish full-movie behaviour in the final eight-MiB
hardware-rendered configuration. Absolute audible lip sync, output-device
latency and prolonged playback remain unverified.

Music uses prerecorded ADPCM streams/samples; sampled SPU2 pitch 0xEB3
corresponds to nominal 44.1-kHz source playback, resampled to the frontend's
48-kHz output. VESA itself does not require repitching the music.

The existing coherent four-matrix camera/pose interpolation is preserved.
A private MAX camera guard widening experiment is excluded: an out-of-range
projection component alone did not establish an interpolation defect, and
changing cut-detection thresholds without real camera-motion evidence is
unjustified. Tests and sampled fights do not prove every camera cut, stage or
effect at every unlocked rate.

## Validation and limitations

Cold boots reached fights through the public option path on both renderers,
including default 32-MiB EE memory and native optimizations enabled/disabled.
Tests cover mode gating, state compatibility, disc lifecycle, swizzled
addresses, full-height MIPS visibility and patch composition. Applicable
fixtures passed Linux sanitizers, ARM64 and MinGW/Wine, with touched-unit
Apple compile-shape checks.

The complete integration suite finished with four failures also observed on
the exact parent: d3dshader, gldevice, iopglue and vkdevice. It did not pass
unconditionally. An earlier isolated GSdx bundle run additionally failed a
paraLLEl-GS no16 Vulkan-1.1 cross-format case without retaining the child
status/log. Exact-parent/candidate controls and the later complete run pass;
the cause of that earlier failure remains unexplained. Failure diagnostics
now retain status and validation output.

Idle synthetic OFF comparisons against exact parent 2eec1bdad use identical
profiling controls and retain mixed tails. They show no measured 60/90/120-Hz
budget overruns, not a speedup or an eight-MiB game performance guarantee.
Hardware/driver performance outside these lavapipe controls remains untested.

Sampled Vulkan runs report zero specialized shader builds on frame threads,
but pipeline-library links and some shaderless output-library creation still
occur during play in the existing renderer. This feature does not establish
stutter-free rendering or remove all existing draw-path pipeline creation.


## Follow-up: floor, VS borders and replay load ordering

USA SLUS-20001 only; the display fingerprint now also verifies the eight
floor-culling instructions, VS callsite and two file-loader instructions.
OFF and hint-disabled AUTO retain the existing unmodified game path.

The separate floor routines at 00340588 and 003408B0 still culled against
448 rows after the viewport became 480 rows. Their floating-point and
integer vertical limits are now 1808..2288 instead of 1824..2272. Horizontal
limits are unchanged. Slot 75, followed for 1,200 frames with 120 captures,
showed 15 changed captures: missing floor coverage was filled, with no
previously nonblack pixels changed to black. This is a geometry/culling
correction, not a screen-space stretching pass.

The VS artwork remains 448 rows. Its hook calls the game's actual sprite
rectangle helper (003DBCF0), drawing opaque black in just the added top
and bottom 16 rows before tail-calling its original filter setup. A cold
boot comparison at 60 FPS preserved the central 448 RGB rows exactly and
made both borders black. Helper 003E1888 emits a line primitive and is not
used. The border stub owns FDDD0..FDE23; the separate empty GIF packet at
FDDC0..FDDCF and effect stubs ending at FDDB0 are unchanged.

Slot 79 reproduced an intermittent final-win transition problem. Four
unmodified control runs (including save-only and save/reload during the
pending transfer) all stopped in ending phase 2 with sound-bank file 2D
pending. A hardware watchpoint on the relocated RSPU2DRV callback caught
the reader registering its completion callback (module+2FF0), followed by
music-stop cleanup at module+5DCC restoring a saved null callback. DMA7
then completed its full 174,720-byte transfer, but the reader's software
completion flag stayed zero. IOP idle execution and sceGsSyncV polling were
symptoms, not proof of a stalled VSync or a kernel panic. These tests do
not establish that savestate serialization itself loses a callback.

The EE File_Update hook at 0039816C now additionally waits for the game's
stream-idle acknowledgement (status bit 6) for file 2D directed to SPU2.
It preserves the original busy-bit-0 check for every request. Other file
IDs and ordinary EE reads keep the original predicate. File 2D is the
ending replay sound bank, loaded by 0035D300 from 003AD240 after music was
stopped. Waiting keeps stop cleanup ahead of the new bank's DMA callback
ownership. No guessed frame delay, synthetic interrupt, forced completion
flag, discarded bank, replay skip, or renderer timing change is involved.
The guard occupies FDE30..FDE77 inside the existing owned code reservation.
An initial 12,000-frame guarded run played all eight stage indices 0..7.

Existing enhanced states receive a code-only upgrade after successful
state reading while both CPUs are parked. All original-or-current code
words, including required zero delay slots, are validated before any
write. Changed instructions invalidate compiled code before replacement;
already-current instructions do not. Projection, framebuffer templates,
DMA state, sound state and replay progress are not rewritten. A state
already stuck after its callback was lost needs a save from before that
transfer, such as slot 79; this upgrade does not fabricate completion.

The new tests execute the production MIPS floor/border and replay-guard
instructions. The replay oracle exhausts 256 status values, nearby file
IDs and SPU2/EE request flags for OFF and all three enhanced modes. Both
tests fail against the previous production tables and pass with Linux
ASan/UBSan, ARM64 and MinGW/Wine. Mutable-state preservation, bad-code
rejection before mutation, and idempotent imports are also checked.
No duplicate pixel buffer or intermediate copy was introduced or removed:
the border packets use the game's existing packet storage; small code
word copies preserve alignment/aliasing safety on state import.


Further validation: a second production run from the untouched slot 79
also completed all eight recorded replays. Save-only and save/reload while
the bank DMA was active both completed. paraLLEl-GS at 120 FPS reached the
first replay from the same untouched save. At 60 FPS a cold boot with an
artificial final-round trigger completed the bank load and replay path.
Matching-rate controlled ending entry passed the bank loader on GSdx at
90 FPS and paraLLEl-GS at 60/90 FPS. These controlled entries are not full
arcade playthroughs. An 8x GSdx Vulkan / unsynchronized-download smoke test
loaded slot 75 and presented 30 frames at 5120x3840. No real-GPU performance
or stutter claim follows from these software-Vulkan tests.

Two separate harness limits reproduced with the previous delivered build:
importing the 120-FPS slot 79 at 60 FPS remained in the fight, and the
90-FPS cold automation remained in initial round setup without reaching
its forced-win trigger. Their game-mode/round/stage fields matched the
old build's controls. Neither reached the ending file-2D guard. They are
not counted as successful full-playthrough tests or fixed by this work;
keep the FPS setting matched when using slot 79. The fixed callback race
was reproduced independently at the user's original 120-FPS setting.

## Display Output Hint: cable 480p and VESA

The global option is now `Display Output Hint (Restart)` with `Stock`,
`Progressive (Cable)` and `Progressive (VESA)`. The default is VESA, as
explicitly selected by the user. Stock and Display Enhancements OFF leave
the USA display code and four-MiB allocation unchanged. Older frontends
that supply only `pcsx2_nointerlacing_hint` still map enabled to VESA and
disabled to Stock. Other legacy game patches retain their supported
non-interlaced conversion; the hint does not invent VESA support for them.

USA CRC 67454C1E now has two genuine progressive outputs. Cable selects
SetGsCrt mode 0x50 (DTV 480p); VESA keeps mode 0x1A. These mode identifiers
and the DTV active-area origin are corroborated by ps2sdk graph_mode.c:
https://github.com/ps2dev/ps2sdk/blob/master/ee/graph/src/graph_mode.c

Both paths retain full 640x480 rendering, PSMCT24 and the existing eight-MiB
layout/quality upgrades. Cable centres its 1280-clock display in the
1440-clock DTV area: DX=232+(1440-1280)/2=312, DY=35, MAGH=1,
DW=1279, DH=479. The framebuffer is 640 pixels wide; the DTV timing envelope
does not imply a new 720-pixel render buffer. VESA retains DX=276, DY=34.
Cold runtime captures confirm these registers on Vulkan and paraLLEl-GS.
SMODE2.INT is zero on both. FFMD remains one; FFMD does not turn a
non-interlaced scanout into field rendering.

The verified boot plan supplies exact 60000/90000/120000-mHz cable cadence,
using the existing internal progressive-rate field. With no override,
ordinary DTV 480p retains 59940 mHz. Unsupported override rates also retain
that original default. No renderer source or shader changes are required.

Save-state display tags distinguish cable modes 9/10/11 from existing
VESA modes 1/2/3 despite identical memory sizes. Matching states load;
cross-output states are rejected before EE RAM changes. Existing VESA
state identities remain valid. No state is silently converted between CRT
modes. Mode/geometry changes remain restart-only.

Validation: twelve cold runtime cases across both renderers, including
Stock, OFF, cable AUTO, VESA AUTO, cable MAX at 90 FPS, and cable MAX FX at
120 FPS, with native optimizations enabled. Four actual state-load cases
cover matching and cross-output rejection; rejection preserves all 32 MiB
of EE RAM. Ten touched-unit MinGW/Apple shapes and C89/sanitizer plus
MinGW/Wine output-policy tests pass. These are boot and state checks, not
an exhaustive scene-by-scene gameplay or performance claim. Additional regional display ports and PS3-style HUD work remain unfinished.
The PAL database entry was removed after its separate progressive
reimplementation; see PAL_DISPLAY_RESEARCH.md.

No payload copy or staging was introduced or removed: three output-specific
boot words compose with the existing verified patch tables. Existing
emulation snapshots retain their original lifetime requirements.
