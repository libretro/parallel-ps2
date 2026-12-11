# Tekken Tag Tournament Display Enhancements

Implemented target: USA SLUS-20001, ELF CRC `67454C1E`, with 100 verified
file-backed word fingerprints. PAL and Japanese executables are unsupported.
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

AUTO modes activate only when the no-interlacing hint is enabled at content
load and the verified USA executable is loaded from a disc image using
Vulkan GSdx or paraLLEl-GS. They select eight MiB of GS memory before renderer
construction and VESA1-A 640x480 progressive output. Unsupported titles,
renderers, ELF overrides and OFF retain four MiB and receive no display writes.
Changing mode or hint requires restarting content. The old USA hint patch is
removed; the global hint and other games' patches remain.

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
