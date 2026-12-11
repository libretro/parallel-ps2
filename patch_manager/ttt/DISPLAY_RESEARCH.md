# Tekken Tag Tournament Display Enhancements

Implemented display targets: USA SLUS-20001 CRCs `67454C1E` / `E84C9242`,
and European SCES-50001 CRCs `0DD8941C` / `D07E8F35`, with 200 verified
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
profiles allocate eight MiB before renderer construction. Cable renders
720x480 with a 768-pixel storage stride; VESA renders 640x480. Unsupported images, renderers and external ELF overrides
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

## VESA geometry, memory and effects (640-wide)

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

## Display Output Hint: initial 640-wide cable implementation (historical)

These initial checks asserted the emulated GS registers. They did not
establish the full delivered cable image extent on paraLLEl-GS: later pixel
checks found the cropped output corrected in the 720-wide follow-up below.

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


## Cable 720x480 follow-up

Cable now fills the DTV 480p active width with 720 rendered pixels. VESA
remains 640x480. This is a coordinated game geometry change, not a change
to the timing label alone. The visible width is 720, FRAME/DISPFB storage
stride is 768 (FBW=12), XYOFFSET X is 0x6980 and SCISSOR X1 is 719.
The original ten clear strips become 72 pixels wide without growing their
packet allocation. Horizontal floor/primitive CPU visibility limits are
expanded alongside the GS viewport. Vertical 480-row behavior is retained.

The 720 samples retain the selected physical display aspect ratio. A 9/8
horizontal pixel correction composes with the existing widescreen projection
factor, including widescreen OFF (stock 4:3 field of view). Logical UI GIF
coordinates receive the same 9/8 correction around the GS origin. This does
not implement the separately planned PS3 HUD/menu layout. The helper uses
the existing packet storage in place, validates the entire bounded packet
before mutation and supports PACKED/REGLIST XYZ2/XYZF2/XYZ3/XYZF3 registers,
multiple tags and multiple loops. Unsupported IMAGE packets are unchanged.
Readable USA2 reference assembly is in tests/cable720/guest.S; other builds
retarget the engine pointer and external tail jumps.

Movie coded dimensions and source texture coordinates are preserved. Only
the output environment, destination width, stride and scissor change.
The custom display wrapper rounds 720 to a 768-pixel storage stride without
changing the visible width to 768. PAL movie call sites and their differing
delay-slot argument sequences are fingerprinted independently.

Actual Cable DISPLAY is DX=232, DY=35, MAGH=1, DW=1439, DH=479, INT=0.
PAL's SDK adds 16 horizontal clocks; its patched input compensates for that
offset. VESA offsets and geometry are unchanged. Cadence remains the
existing exact 60/90/120-Hz emulation policy.

Physical address tests verify main colour pages 0..179, AUTO Z16S pages
512..607 and MAX/MAX FX Z24 pages 512..691. USA MAX FX shadow pages
210..273 and PAL pages 220..283 remain disjoint. The obsolete field-copy
draw remains replaced by the empty packet. This change adds no pixel-buffer
copy, staging allocation, shader or pipeline variant. paraLLEl-GS also
receives the timing correction described below.

Cable state identities are now 25/26/27. Old 640-wide Cable states (9/10/11)
are rejected before importing RAM; they are not silently reinterpreted.
VESA state identities remain 1/2/3. Resume checks the complete added immutable
code prefix before any code migration, excluding mutable framebuffer
setup templates. Boot application validates both word tables before writing
and skips already-current words. OFF and Stock retain their previous path.

USA 67454C1E/E84C9242 and PAL 0DD8941C/D07E8F35 each have 200 original
file-backed fingerprints. The generic verifier's fixed bound is 256 words;
its corresponding seen-word bitmap is expanded with that bound. No extra
ELF payload copy or second identity pass is introduced.

Validation results and remaining scene/audio/performance limitations are
recorded with the delivered mailbox. Cold boot and sampled gameplay do not
establish every stage effect, ending replay or prolonged FMV sync behavior.


### paraLLEl-GS component timing correction

The earlier component scanout branch grouped progressive CMOD=0 / LC=32
with the cropped NTSC 640x448 mode. Reading emulated DISPLAY alone missed
this: a 720x480 GS raster was delivered as a cropped 640x448 image. A C89
mode helper now recognizes precisely CMOD=0, LC=32, INT=0, SYNCV.VDP=480
and selects a 720x480 active area, horizontal clock divider 2, and origins
116/35 (232 GS clocks horizontally). NTSC, PAL, VESA, interlaced and other
vertical timing families retain their existing paths.

Synthetic four-quadrant packets validate the complete delivered raster
through read circuit 1, read circuit 2 and both circuits composed. The
mode oracle exhausts all two-bit CMOD, seven-bit LC, INT and eleven-bit VDP
values, and rejected modes leave its output untouched. The fix adds no
shader, pipeline selector or payload copy. A single unblended circuit can
use the existing raw-circuit return instead of the old cropped composition.

The local lavapipe device clamps a requested ordered 32-sample grid to its
supported 8-sample rate. High-resolution scanout therefore falls back to
2x (1440x960 for Cable); this is not evidence that 4x works on a real GPU.
GSdx's 8x smoke test produces 5760x3840. These short software-Vulkan runs
do not establish real-GPU speed, stutter or prolonged playback stability.

### Cable pause/command-list panel correction

The pause frame builder commits directly at USA2 `0x003DC734`, USA1
`0x003DC694`, and PAL `0x003DD854`. Its straight-line packet is 432 bytes,
within the existing 1024-byte validation bound. Route this builder through
the same conversion as the background; retain its original stack-restore
delay slot. Fingerprint both the original tail jump and delay instruction.

The gradient uses ten register descriptors, including a fourth XYZF2 in
nibble eight. GNU O32 gas expands `ld t4,8(t1)` into two 32-bit loads;
only the lower register was subsequently consumed, leaving that corner
unscaled. Encode the real EE64 LD explicitly, with a NOP in the previous
second-load slot, preserving helper addresses. Tests execute the installed
words for 10- and 16-register PACKED/REGLIST packets in both draw contexts.
The reference assembly now produces exactly those words.

Existing 720-wide states retain their tag and geometry. Resume accepts
only the exact known old pair of descriptor loads and original panel jump,
validates all other immutable/resume words first, then repairs these three
words with code invalidation. Unknown or partially changed helper code is
rejected before mutation. VESA/OFF do not install this correction.

### MAX UI depth ordering and SDK DTV phase count

The main Z24 upgrade exposed a separate UI dependency. Glyphs still emit
Z=0xFFFF; menu frames/gradients use XYZF2 Z=0xFFFFEE, whose low sixteen
bits stored as 0xFFEE under Z16. Under Z24, stage geometry and the panel
can instead occlude the text. Convert the scalar 2D packet depths from
sixteen to twenty-four bits as `(z16 << 8) | (z16 >> 8)`, preserving their
ordering and maximum. XYZF2/XYZF3 require different field locations in
PACKED versus REGLIST; padding, fog and ADC remain intact. XYZ2/XYZ3
receive a full 32-bit store of the expanded 24-bit value.

The shared helper occupies F7800..F7A0F and its context-1 bridge
F7FC0..F7FC7, in the unused byte gap between snapshot storage ending at
F7500 and FPS executable code starting at F8000. A separate E0000 page
candidate failed the real state-82 runtime check and is not delivered.
The selected gap shares a CPU page with snapshot storage, so this change
makes no claim that compiled-helper invalidation has no performance cost.
The conversion remains in place and appends no packet data. Flags at FDE88 select Cable X expansion
and/or MAX Z promotion. VESA AUTO remains untouched; VESA MAX receives
only depth promotion. Both PAL identities borrow the same immutable table.

Intercept the engine's scalar context-1 commit so announcements/help text
which bypass individual quad wrappers are covered. The common wrapper enters this helper, and the five old direct
wrappers use their original commit again. Both routes return past that hook, replaying the original stack allocation and EE64
S4 save exactly, so no packet is converted twice. The stage's VU-generated
GIF geometry takes its existing path. State resume verifies the complete
installed helper and hooks, or the exact old entry prologue, before any
migration writes; the previous Cable helper versions remain recognized.

State 82 also programs SYNCV=0x00C78C0001E00006, with VDP=483, at CMOD=0,
LC=32 and INT=0. The SDK's phase count must select the same 720x480 active
area as VDP=480. The old 480-only predicate fell back to the cropped
640x448 NTSC envelope. Accept exactly the two observed counts and test
both with independent read circuits and their composition; other timing
families remain on their existing paths.

### Progressive command-list height

The command-list frame used height 330 with four 72-line content rows,
leaving the old 448-line layout inside the 480-line output. Use height
362 and four 80-line rows, expanding the 288-line content/scissor and
scrollbar range to 320 and its fixed-point numerator from 1152 to 1280.
Keep the 18-line name stripe and expand each 54-line command body to 62.
Update scrolling strides, wrap distances, short-list fill and restored
full-screen scissor together. The frame now ends near line 476. Original
instructions are verified at 14 sites in USA2, USA1 (text offset -A0),
and PAL (command-function offset +1138, not the earlier UI offset +1120).
Both PAL executable identities must pass the same original-word checks.
These words belong to every progressive quality level, including VESA
AUTO, and remain untouched with Display Enhancements OFF or Stock output.
Old enhanced savestates accept exactly the original or upgraded words;
unknown words reject the load before any repair.

### Command-list fill and GS clip coordinates

The 80-line rows themselves cover the frame, but the row builder adds
sixteen lines when it forms GS Y coordinates. Its SCISSOR window used
unadjusted logical top/bottom coordinates, clipping the last sixteen
lines and exposing the stage inside the frame. Add sixteen to both clip
edges, keeping the content viewport exactly 320 lines and all row/scroll
geometry unchanged. Both wrap paths use the same physical bottom. This
needs three guest instruction changes per executable family, no extra
primitive, shader, code cave, allocation or packet copy. Resume recognizes
the original 288-line and previous 320-line clip instructions before
upgrading to the corrected physical bottom; unknown instructions fail.

### Saturating UI depth before promotion (slot 96)

Frame-advancing slot 96 without input reproduces stage/neon geometry over
both lifebars on callbacks 210 and 211. Scalar HUD packets contain depth
values above 0xFFFF. The old converter read only their low sixteen bits,
wrapping values which the GS clamps to the maximum Z16 depth. Saturate
the complete XYZ2/3 32-bit or XYZF2/3 24-bit input at 0xFFFF first, then
expand that value to Z24. Strip XYZF fog/padding before the comparison and
preserve those bits on write. The ordinary 0..65535 mapping is unchanged.
The R5900 helper now ends at F7A3F; its entry and bridge stay fixed.

New savestates validate the full corrected helper. Old enhanced states
validate the complete exact previous helper before it is replaced; mixed
or corrupted versions fail before any writes. The per-region engine and
return addresses remain independently retargeted. Tests include 0x10000,
0x1E401, 0xFE48FE, 0xFFFFEE, 0xFFFFFF and unsigned high-bit XYZ inputs,
plus the existing exhaustive sixteen-bit sweep and wire-layout checks.

### Cable crowd culling width

The crowd/model clip routine (USA 2.00 `34B3F8`) receives an already
aspect-adjusted screen matrix. Multiplying its bounds by 16:9/21:9/32:9
again would over-expand the view. However, its separate clip template
still used screen X `2048 +/- 320`, even with Cable's 720-pixel raster
and X offset 1688. Change only X to `2048 +/- 360` (1688..2408). VESA's
640-pixel bounds remain unchanged. Preserve all Y, Z and W bounds.

The original eight-float template is unique in each inspected executable:
USA 2.00 `454340`, USA 1.00 `454240`, both PAL builds `4586F0`. The
constructors copy it to two fixed owner records, then each frame copies
those records to scratchpad for eight-corner model/shadow clipping.
Owner clip-vector addresses are USA 2.00 `1FC0CC0`/`1FC2340`, USA 1.00
`1FC0BC0`/`1FC2240`, PAL `1FC4BC0`/`1FC6240`. They follow the independently
checked owner addresses in the per-build constructor callers, plus 1640.
Patch the template at boot and repair exact old X pairs in saved owner
records once at resume. Zero or unknown owners are left alone. There is
no new per-frame callback, guest instruction, allocation or packet copy;
the game's scratchpad snapshot stays because it owns the frame's input.

USA slot 82 with lateral movement reproduces missing crowd members at
both edges at 32:9. A diagnostic entry hook fixing X at every model call
and the saved-owner repair produce byte-identical images for all 400
callbacks. Against the parent, 253 callbacks gain edge crowds. Disabling
the entire clip routine is incorrect: it draws models behind the camera.
The regression covers four CRC profiles, all enhancement levels, Cable,
VESA and OFF, exact old-state repair, idempotence, unknown owners and
preservation of the six other vector components. The parent fails it.
PAL/USA 1.00 addresses are verified from retail executables and tested
synthetically; this crowd-specific playthrough uses USA 2.00.

### Character-select lower-body group

USA slot101 exposes Michelle's waist edge on some animation poses in the
480-line output. The character-select renderer intentionally skips the
second of two groups of five mesh lists when GP-relative flag -26928 is1.
The model is complete: clearing that flag renders the lower body, and a
half-scale projection control exposes both legs. No missing mesh needs
substituting. Keep normal camera scale and framing in production.

The setup at USA2 `3AF990..3AF9A4` tests mode5 and sets this flag to1;
other modes clear it. Change only the mode5 store to store zero. USA1's
store is `3AF8EC`; PAL's is `3B0404` with GP offset -26936. Fingerprint
all six instructions independently in four retail ELFs. Repair a saved
flag of1 once on resume only if the saved mode is5. Stock/OFF retain the
original torso-only selection behavior. Cable and VESA get complete
models at all enhancement levels. There is no new host per-frame callback, allocation or packet copy.
The enabled lower-body group adds guest physics work and geometry to
selection draws; this is not a zero-cost rendering claim.

The crowd clipper is not called in this scene. Disabling native VU1
optimizations and changing the two missing float rectangle-intersection
bounds both leave the baseline images identical; neither is this fix.
A half-scale projection with the original flag draws only the torso;
the same projection with the flag cleared draws the complete body.

Enabling the draw group alone exposes a second selection-specific gate:
USA2 `34D2EC` creates a mode5 flag used to skip physics records whose bit0
is set (`34D3C8..34D3DC`). Xiaoyu's lower-body geometry then stretches
into a turquoise diagonal. Clear this local gate as well so those records
are updated. Other modes already use zero there. This is separate from
world-velocity initialization and does not enable that gameplay path.
Disabling both native VU1 and native pose optimizations leaves the bad
image identical; clearing this physics gate removes the diagonal.

The normal-scale production correction matches the two-word diagnostic
control exactly on the supplied Xiaoyu reproduction. Cable selection
captures at16:9/21:9/32:9, GSdx Vulkan and paraLLEl-GS, and the transition
from slot101 into a normal fight were exercised. Tests cover old code
and latched-state migration, unknown flag preservation, idempotence,
Stock/OFF and all enhancement levels across four independently mapped
retail profiles. The parent fails the new regression.

Preview detail was checked by taking the same selection into the fight,
keeping costumes matched. Michelle's two base sections and two second-
pass sections have identical vertex/palette hashes, strip counts and
triangle counts in both scenes: base upper4952 and lower1564 triangles.
Xiaoyu's base upper4426 and lower1792 strip triangles are also unchanged;
her runtime face/strip data differ, so byte identity is not claimed for
her. This establishes no higher-detail preview variant for these assets.
A comparison with an unrelated older Xiaoyu state initially used a
different costume and was not a valid preview-versus-game comparison.
The model format reference used for decoding the captured local assets
is https://github.com/openkumite/ok_tekken_tag_converter/blob/main/docs/FORMATS.md
No external implementation code was copied into the production patch.


### Cutscene fade A+D vertices (slot 105)

The USA slot105 intro emits its black fade as PACKED A+D writes to RGBAQ
and XYZ2, with raw GS64 coordinates and Z=0xFFF0. The direct-descriptor UI
parser previously skipped A+D, leaving the fade at the old 640x448
rectangle and its unpromoted Z16 depth behind Z24 scene geometry.

Decode the embedded GS address only for PACKED A+D. Apply the same Cable
X expansion and saturating Z16 promotion using the raw GS64 vertex
layout; preserve the address, fog and nonvertex writes. REGLIST's reserved
A+D descriptor remains untouched. Both register address high bits and
XYZ2/XYZF2/XYZ3/XYZF3 are covered by executable guest tests.

Expand only the black fade template's Y edges from 0x7200..0x8E00 to
0x7100..0x8F00 (480 lines). Keep the 640-wide source X coordinates so the
packet helper expands them exactly once for Cable; VESA keeps them.
The generic quad writer rewrites Z each draw, so changing template Z
alone cannot fix this. Boot and exact old-state migration cover the four
verified USA/PAL CRCs. Alpha timing, white transition templates and stock
output are unchanged. Slot105 runtime validation is USA; regional geometry
is fingerprinted, not a claim of captured regional cutscenes.

The helper remains bounded to 1024-byte scalar packets and validates the
entire span before mutation. It grows from 576 to 624 bytes, with no new
allocation or packet copy. Complete previous helper versions are accepted
for paused savestate upgrades; damaged installations fail before writes.


### Title carousel clipping (slot106)

Stock rendering clips the title carousel to logical GS rows315..417,
leaving the outer entries half hidden by the scrolling effect. Progressive
output moves the 2D vertices down16lines relative to the stock draw offset,
but the title call retained its old SCISSOR limits. Add16 to both Y limits
(331..433), preserving the103-row inclusive span and all menu animation positions.
Only two immediate operands in the title routine change; other clipping
calls, alpha gradients and UI geometry are untouched. USA2.00 slot106
matches the stock-resolution OFF mask with this correction. Independent
USA1/PAL fingerprinting and exact old-state upgrades cover four CRCs.
No extra guest instruction, host callback, allocation or copy is added.


### Mode-8 cutscene pass ordering (slot105 hair)

USA2.00 slot105 has a one-presented-frame scalp-hair dropout at callback138
(120FPS, Native Optimizations enabled); the ponytail remains. Removing
host VU1 or pose optimization separately does not change it. Removing only
the guest stage batching hook fixes it; removing the strip copy hook does
not. A diagnostic excluding source block0x12B4C00 from batching restores
hair while leaving other batches enabled. This is a runtime address used
only for diagnosis, never a production identifier.

The general pass reorderer's equivalence is not established for this
cutscene. Route its mode-8 stage-construction calls through the existing
original loader, leaving gameplay batching, host VU1/pose, decompression,
strip copy and other modes enabled. The verified USA2 mode is the halfword
at0x5F5C20. Add a nine-instruction, allocation-free guest guard in the
optimizer's owned spare area0xFF2D8..0xFF2FB. No copy is added or removed.
It costs a mode check at stage construction; cutscenes forgo the stage draw
reduction. The precise internal ordering/timing failure is not claimed
as resolved. Existing already-reordered stage buffers in an older mid-scene
savestate are not reconstructed; load before stage construction (as in105)
or reload the scene. The guard does not change original/OFF behavior or
add regional graphics-stack support.


### Movie target stride and initialized-state repair (USA1 FMV state)

The movie constructor derives FRAME_1.FBW from the coded movie width,
while Cable DISPFB reads the 768-pixel (FBW12) display layout. Movie source
BITBLTBUF/TEX0 remain FBW10 for640coded pixels and must remain so. Set only
the destination FRAME constructor argument to12 in Cable. Independent
retail patterns identify USA2/USA1/PAL call delay slots39D494/39D40C/39DF24
(the last shared by both PAL executables), calling the FRAME register writer.
Their original SRA a2,a2,6 words are fingerprinted; VESA retains them.

An initialized FMV state also contains its persistent seven-qword setup
and the GS's old active context. Updating RAM alone removes much wrapping
but leaves a stale partial strip. While both producers and the ring are
parked, recognize the exact mode2 movie packet, patch only FRAME_1 from
010A0000 to010C0000 and synchronously replay its register-only setup through
the shared GS entry point. This rebinds both renderers without a draw or
shader/pipeline work. No insertion into a partial GIF tag is permitted.
Unknown, truncated, inactive, already-current and OFF/VESA packets are left
alone. The borrowed guest packet is consumed before EE resume; no packet
snapshot, allocation or retained pointer is added. Source textures, coded
dimensions and movie decoding remain original.

USA1 supplied-state and cold-playback captures establish the stride mismatch
and repair. Regional mapping is independently fingerprinted and tested;
regional movie runtime coverage is reported with the mailbox. Old complete
Cable code prefixes migrate the known old constructor instruction after
full validation, rejecting unknown code before any writes.
