# Tekken Tag Tournament display research

This records verified constraints for a future Display Enhancements option.
It does not describe an implemented option. The supported research target is
USA SLUS-20001, executable CRC `67454C1E`. PAL and Japanese builds have not
been verified.

## Requested behaviour

- `AUTO` (default): activate only with the global no-interlacing hint.
- `AUTO (MAX)`: the same activation condition, with a Z24 upgrade.
- `AUTO (MAX FX)`: MAX plus a 512x512 PSMCT16S fighter-shadow target.
- `OFF`: preserve the original game and renderer behaviour.

All three AUTO modes are intended to use 8 MiB of GS memory and VESA1-A
640x480 progressive output. Preserve PSMCT24 in all three modes. The initially
requested PSMCT32 conversion was withdrawn after the texture-sharing
failure below was demonstrated. Keep the global hint; remove Tekken's old
hint patch only when the replacement is complete. Configuration and memory
layout must be latched before GS construction, with restart required.

## What the USA game actually uses

The initial `Gfx_Init` calls at `0x398940` set up 640x224 display buffers.
Those calls do not establish the scene rendering resolution. The scene
templates at `0x518BF8`, `0x518C00` and `0x518C08` select:

- FRAME `0x010A0000`: base page 0, width 640, PSMCT24.
- XYOFFSET `0x0000720000006C00`: vertical origin for 448 lines.
- SCISSOR `0x01BF0000027F0000`: 640x448.

Gameplay draw tracing in the supplied state confirms ZBUF
`0x3A0000D2`: PSMZ16S, page 210, writes enabled. Z24/Z32 register writes
also occur in setup/display passes with depth writes masked; their presence
does not establish the scene's depth precision.

A 24-frame trace with the existing 120-FPS configuration sampled 700,602
referenced vertex entries. Of these, 336 exceeded 65535, all exactly
`0xFFFFFF`. This is evidence for an effectively 16-bit scene-depth range
in that capture, not proof covering every stage, effect or camera distance.

The local matching decompilation identifies `Cam_SetDistance` at
`0x38DA28`. Its projection calls use zmax 262140 and 196604, near 64 and
far 196608. VU programs use FTOI4; packed XYZF discards four fractional
bits. Changing ZBUF format or scaling already quantized integers alone
does not establish additional useful precision. MAX needs consistent
projection, clipping, clear, comparison and fixed-depth effect handling.

## Why PSMCT32 is not a harmless upgrade

The game stores textures in bytes that PSMCT24 framebuffer writes spare.
Indexed gameplay tracing confirms:

| Format | Texture block | CLUT block |
| --- | ---: | ---: |
| PSMT4HL | `0x0000` | `0x3F7A` |
| PSMT4HH | `0x0000` | `0x3F75` |
| PSMT8H | `0x0A00` | `0x3FC8` |

Changing scene FRAME and initialization colour formats to PSMCT32 in the
private prototype visibly corrupts HUD and menu graphics. At one gameplay
checkpoint, 35,118 of 307,200 RGB pixels differ; the audio hashes agree.
The 3D scene remains intact. Retaining PSMCT24 preserves this sharing and
already provides 24-bit RGB. PSMCT32 would add stored alpha, not RGB
precision, and would require verified texture relocation/conversion.

## Progressive geometry prototype

The old hint patch is not a complete progressive conversion. It changes
the ResetGraph FFMD argument and display-buffer height while retaining
interlace INT=1. It also changes the second display environment's base.

A private software-renderer prototype selects VESA1-A (`0x1A`), with
SMODE2.INT=0. Physical FIELD remains fixed. Movies still need alternating
software decode phases; the 90/120-FPS patches already supply such a phase.
Their handler changes and 60-FPS restoration writes must compose with the
new display patch.

The field-copy drawing payload can be replaced with an empty EOP GIF tag
while retaining setup and DMA completion. Removing the whole display-chain
kick stalls the render queue. This is not equivalent to disabling frontend
deinterlacing.

The full-height prototype changes the static scene templates' XYOFFSET Y
from `0x7200` to `0x7100`, SCISSOR Y1 from 447 to 479, and ten clear strips
from Y `0x7200..0x8E00` to `0x7100..0x8F00`. The scene and HUD move down
16 pixels and additional vertical scene area is available. This fills the
480-line viewport rather than stretching the original 448-line image.
Runtime templates at `0x518A20/30` and `0x518AA0/B0` are initially zero in
the ELF and are populated from the static templates; do not fingerprint
their later values as original executable data.

For this four-MiB feasibility experiment only, Z16S moves to page 150.
Colour uses 150 pages and depth 75, leaving textures beginning at page 280
intact. This is not the final expanded-memory layout or a validated map of
all resource lifetimes. Z24/Z32 use 150 pages at this resolution, including
the storage byte not used for Z24 precision.

GSdx's existing VESA baseline and PS2SDK's VESA offsets differ. A private
alignment workaround removes the cropped HUD and black bottom strip, but
must not be shipped as a cross-renderer game patch without reconciliation.

## Timing and memory integration still required

`GetVerticalFrequencyMilliHz` returns a fixed 60000 for VESA, bypassing
the NTSC rate used by the FPS Patch Manager. Frontend FPS reporting alone
does not fix this. The NTSC setting also includes a 0.11-Hz compensation
for the counter's progressive NTSC adjustment; that compensation must not
be carried into the VESA rate.

The three USA movie files (file ids 14-16) contain 640x448 MPEG-2 video.
Their sequence headers declare 30 FPS. Sorting their unique video PES
presentation timestamps gives exactly 3000 ticks per picture on a 90-kHz
clock, with 2034, 848 and 1350 timestamped pictures respectively. A bounded
logical-sector stream from the first file also probes as 30/1 with FFmpeg.
This evidence does not support automatically changing the movie cadence to
29.97 just because the DTV-480p counter path returns 59940 mHz.

Private software-renderer runs exercised all three movies at emulated
60000, 90000 and 120000 mHz, with the full-height PSMCT24 prototype. All
nine runs drained their picture queues and accounted for every timestamped
picture. The probe derives the read index from `(write - count + size) %
size`; it includes the final advance when playback becomes inactive.
It compares those advances with cumulative stereo frames accepted by the
libretro audio callback at 48 kHz. During steady playback, the relative
cadence stays within a fixed sampling phase: 16.67 ms at 60 Hz,
22.21..44.44 ms at 90 Hz, and 16.67..33.33 ms at 120 Hz. These are offsets
from the probe's first observation, not measurements of audible lip sync.
No accumulating rate error was observed over any complete movie.

The movie's SPU2 voices retain pitch 0xEB3 in the sampled runs: nominal
44.1-kHz source playback, distinct from the core's 48-kHz output callback.
The soundtrack path uses prerecorded ADPCM streams/samples. Neither its
pitch nor its source data needs to change merely because scanout is VESA.
Absolute audio/video start alignment, output-device latency, renderer
equivalence, state loads and longer repeated-playback behaviour remain
unverified. These experiments do not establish all-stage interpolation
correctness or a completed expanded-memory feature.

The intended title-specific policy is exact 60000 mHz with FPS Unlock off
or at 60, and 90000/120000 mHz for the corresponding unlock settings. The
frontend must report that same cadence, including the off/60 case. This
is an intentional emulated cadence, not a claim that hardware VESA1-A
outputs 90/120 Hz. It must be gated by the validated, latched enhancement
configuration; OFF, unsupported titles and other video modes retain their
existing timing. The production integration is not yet enabled.

GSdx has four-MiB wrap constants shared with fixed array capacities. Its
internal target descriptors also store bases in TEX0.TBP0, which is only
14 bits and truncates an upper-bank address. Internal full-width bases,
cache identity, overlap, invalidation, readback and software JIT masks
must agree; widening the guest TEX0 field would corrupt adjacent fields.

paraLLEl-GS already accepts a VRAM size and derives many buffer/shader masks
from it. Integration, register decoding, readback bounds and its separate
save-state implementation still assume four MiB in relevant places.
The ZBUF page field is nine bits. Allocation alone cannot expose an upper
bank, and the extension must leave reserved-bit behaviour unchanged OFF.

The checked GS-state codec supports explicit four/eight-MiB layouts.
Version 8 remains byte-compatible; version 9 adds a memory-size word.
The common GS-state entry points now select the codec from owned memory.
paraLLEl-GS still has a separate four-MiB-only state implementation.
State layout must be validated before any restore mutation. Boot identity,
exact code fingerprints, reset, state loads and unsupported configurations
must all agree on the latched memory layout before the option is exposed.

## Shadow enhancement constraints

The traced fighter-shadow target uses FRAME `0x0A0401CA`: page 458,
FBW 4, PSMCT16S. Its 256x256 footprint is 128 KiB. The setup packet at
`0x46B180` selects XYOFFSET 0x7800 on both axes, a 0..255 scissor,
and a 1..254 inset scissor after clearing. Depth writes are masked.
Later texture sampling uses the same base with TW/TH 8. This is a
geometry-rendered shadow mask, not a downsample of the scene image.

The approved MAX FX target remains PSMCT16S, preserving its swizzle and
alpha semantics, and increases to 512x512 (512 KiB). It must be relocated:
expanding at page 458 would overwrite allocations above the original
16-page target and wrap the four-MiB address space. Target allocation,
FRAME, TEX0, scissor, clear coordinates and projection scale must agree.
The drafted decompilation is not sufficient evidence for patch constants;
each changed instruction/data word needs executable verification.
No resized shadow implementation is enabled yet.

The inspected lens-flare path draws nine textured sprites into the main
framebuffer. The inspected specular paths use vertex lighting and
highlight/environment-map passes. No separate bloom or downsampled
specular target was found in these paths; this is not an exhaustive claim
about every effect or stage.

## Counter and renderer validation checkpoint

An internal VESA rate override now accepts exact 60000/90000/120000 mHz;
zero or invalid values preserve the original 60000-mHz VESA behaviour.
Other video modes are unchanged. The actual counter save/load path
recomputes rates from the current configuration. The frontend does not
yet activate this field or expose Display Enhancements.

Private paraLLEl-GS Vulkan/lavapipe experiments presented 640x480 output
at all three rates without duplicate frames in the measured runs. The
60-Hz run cold-booted through character selection and gameplay; 90/120-Hz
runs imported the private progressive gameplay state. These are output
and cadence smoke tests, not physical-GPU performance results, expanded
memory validation, or proof of camera/pose equivalence across all scenes.

## Isolated 512x512 shadow prototype

An executable-verified private experiment retains the original 448-line
scene and relocates the shadow target to pages 140..203, inside space
freed by removing the old field-copy draw. This is a safe isolated
four-MiB test layout, not the final 480-line expanded-memory layout.

The shadow projection numerator is constructed by `lui at,0x4380` at
`0x34250C`; changing its immediate to 0x4400 doubles 256.0 to 512.0.
The suspected literal at `0x5F57F4` is unrelated and is left unchanged.
The texture descriptor is constructed at `0x356C2C`/`0x356C38`:
`0x20A13940` becomes `0x64A21180`, with the upper word still 0xE.
This selects page 140, TBW 8, PSMCT16S, TW/TH 9. FRAME becomes
`0x0A08008C`; XYOFFSET becomes `0x0000700000007000`; the full/inset
scissors become `0x01FF000001FF0000` / `0x01FE000101FE0001`.
Clear coordinates change consistently to the 0x7000..0x9000 rectangle.

The private software-renderer run cold-booted through gameplay with an
intact HUD and visible shadows. A subsequent 50-frame gameplay trace
recorded 100 clear draws, 100 geometry draws into the enlarged target,
and 1339 draws sampling TEX0 `0x0000000E64A21180`. Depth writes remain
masked for this pass. This verifies target generation and consumption;
it does not establish Z24, eight-MiB operation, all-stage compatibility,
or the final production option. No production shadow patch is enabled.

Private paraLLEl-GS/lavapipe state-import smoke tests also completed at
60/90/120 FPS. Each booted 150 frames, imported the private prototype
state and ran 600 more: 750 presented images, zero duplicates, 640x448.
First/last probes agreed on 60000/90000/120000 mHz and SMODE2.INT=0.
All reached gameplay. This does not establish phase-by-phase camera/pose
equivalence or physical-GPU cost. The original software state and these
experiments are research inputs, not distributable game artifacts.

## Explicit-memory pixel addressing checkpoint

`GSOffset.h` now provides a separate `gs_pa_memory_helper` row walker,
prepared by `gs_pa_init_for_memory`. It accepts only four/eight MiB and
rejects invalid sizes without modifying the helper. It preserves upper
bank bits before applying the selected wrap mask, including PSMT4's
nibble-address units, and masks final addresses on all platforms.
The existing helpers, layouts and callers are unchanged. This API is
not yet used to activate an expanded renderer.

The `gsoffset8` suite uses the real swizzle tables for all eight swizzle
families, aligned/unaligned bases, both banks, end-of-memory wrap,
nonzero scan origins and actual Z24 stores preserving the high byte.
Each C/C++ run checks 6,519,798 conditions. Linux, MinGW/native Windows,
AArch64/qemu, Apple-shaped Clang and ASan/UBSan runs passed. A forced
four-MiB-mask negative control fails 1,111,398 conditions. The legacy
pixel suite retains hash `81daaa5b1dbdeff3`. GCC -O2 generated identical
legacy `.text` for GSOffset.c and GSLocalMemory.c before/after this change.

There is no new allocation or copy in this helper. The table pointers
are borrowed from process-lifetime swizzle tables. The broader renderer
integration still needs full-width internal depth/target identities,
matching cache/page bounds and save/load invalidation before activation.

## Common GS-state integration checkpoint

The common `gs_state_freeze` / `gs_state_defrost` entry points now derive
size and codec from owned backing (`m_vm_bytes`). Four-MiB output stays
version 8 and retains the older-layout reader. Eight-MiB output uses
version 9 with the checked memory-size header. Invalid expanded layouts
are rejected before flushing/resetting, and the callback bitmap has room
for 1024 independent pages. Its synchronous borrow contract now states
that the page count follows owned memory. Renderer cache consumers still
need matching expanded bounds before the eight-MiB layout is activated.

The actual entry points were exercised with real eight-MiB wrapped
backing, a full-memory round trip, an unchanged reload, an upper-only
page change, truncated/negative lengths, incompatible headers and an
eight-MiB state rejected by a four-MiB instance. Rejection checks compare
the entire GS object and memory and require zero renderer resets/callbacks.
Linux ASan/UBSan, native Windows/MinGW, AArch64/qemu and Apple-shaped
Clang runs passed, together with the existing 5178-draw packet oracle.
The original entry-point implementation fails the new size-query test.
The separate legacy codec oracle still passes 2,002,401 comparisons.

Creation no longer repeats the first four-MiB clear already performed by
local-memory allocation. Both constructor paths were checked: C++ owns a
fresh GSLocalMemory; software C creates local memory immediately before
GS-state initialization. This removes one 4,194,304-byte boot-time zero
write, without changing reset behaviour. State snapshots still copy the
owned memory because serialized output must outlive the live GS state;
no additional staging buffer, allocation or per-frame copy was added.
This checkpoint does not activate expanded memory or complete the option.

## Depth-bank decoding and table identity checkpoint

The common context-offset path now interprets reserved ZBUF bit 9 as an
upper-bank selector only with explicitly owned eight-MiB backing. This is
an emulator extension convention, not a feature of the PS2 GS. The actual
ZBP bitfield remains nine bits; four-MiB decoding ignores the extra bit,
and raw register bytes remain available to state files unchanged.

The size-aware frame/depth key puts the bank distinction in unused key
bit 36. Explicit eight-MiB paired pixel-offset tables have a separate
pool key (bit 18), generate rows with the full-memory helper, and add the
upper depth base in their normalized units. Invalid memory sizes leave
pool and returned bases untouched. Legacy callers retain the original
four-MiB helper and keys. No new table allocation occurs during lookup.

The `gsdepth8` suite passes 1,464,664 checks per C/C++ run on Linux,
native Windows/MinGW, AArch64/qemu, Apple-shaped Clang and ASan/UBSan.
It checks every nine-bit page and six-bit format combination for key
identity, and reconstructs pixel addresses from prepared row/column
pairs for Z32/Z24/Z16/Z16S at two widths. The real GS-state round-trip
also checks the restored upper depth offset and normalized base. The
previous context implementation fails those two added checks. The
5178-draw packet oracle and legacy pixel hash remain unchanged.
The legacy paired-table function is still 840 bytes with GCC -O2; its
bytes differ, so no byte-identical-code or frame-time claim is made.

This completes common offset preparation only. GSdx target identities,
cache/page bounds, software scanline masks and paraLLEl-GS decoding still
need matching integration before expanded rendering is enabled.

## Dithering observation

A 24-frame USA gameplay trace recorded 23,520 PSMCT24 scene draws and
96 PSMCT16S shadow draws. Every sampled draw had DTHE=0 and DIMX=0:
GS dithering was disabled in both passes. The software renderer's trace
reads the drawing environment associated with each draw, including any
previous environment retained for deferred draws. This capture used the
supplied gameplay state and existing 120-FPS configuration; it is not an
exhaustive test of every stage, menu or effect.

GS dithering applies to 16-bit color output. The PSMCT24 main scene
already stores eight bits per RGB channel. Progressive VESA scanout does
not itself change the game's dithering setting, and no new dithering
change is required by the observed shadow path.

## Non-publishing boot query checkpoint

`cdvdProbeBootElf` reads SYSTEM.CNF's boot path and region without
publishing the region or emitting normal detection logs. The original
`GetPS2ElfName` uses the same parser with its existing publication/logging
behaviour. The probe rejects truncated paths and returns empty/unknown
outputs for failures; this avoids accepting a clipped title identity.
It is intended for paused boot-time planning, not the gameplay path.

The `cdvdbootprobe` suite passes 66 checks per C/C++ run on Linux,
native Windows/MinGW, AArch64/qemu, Apple-shaped Clang and ASan/UBSan.
Synthetic file reads cover PS2/PS1 boot entries, whitespace, absent VMODE,
malformed/empty/missing files, truncation and allocation failure. Queries
preserve the previously published region; normal loading still updates
it. A control using the normal lookup as the probe fails 15 checks.
The parser still streams through one existing temporary sector-buffer
object; no ELF or disc slurp or new per-frame copy is introduced.
The new query is not yet a title/CRC/fingerprint latch or option activation.
## Boot ELF word-verification checkpoint

`elf_verify_iso_words` checks a little-endian ELF32 MIPS executable,
its existing CRC and up to 128 aligned virtual words through file-backed
PT_LOAD mappings. Missing, BSS-only, overlapping, truncated and overflowing
mappings fail closed. It borrows the caller's file object and changes its
cursor; it does not publish ElfCRC, ElfEntry or LastELF. CRC computation
uses the existing reusable 64-KiB streaming buffer, with no full-image copy.

`display_fingerprints.h` records 71 original file-backed words at the
verified USA progressive/viewport/shadow prototype locations. A private
mapped-file harness accepted all 71 in SLUS_200.01 with CRC 67454C1E and
rejected a mismatched expected word. This is not a complete MAX Z24 patch
set, a cryptographic file signature, a boot latch, or renderer activation.
PAL/Japanese fingerprints are not supplied.

The synthetic `elffingerprint` suite passes 39 checks per C/C++ run on
Linux, native Windows/MinGW, AArch64/qemu, Apple-shaped Clang and ASan/UBSan.
It includes two compensating file-word changes that preserve the XOR CRC
but fail the word checks, plus malformed mappings, short reads and global
identity preservation. The existing real-IsoFS identification suite also
passes. The new strict validation does not alter normal ELF identification.

## paraLLEl-GS eight-MiB backend validation (in progress)

The renderer already specializes shader VRAM masks from its configured
memory size. The missing depth-bank decoding is now shared with the common
GS code, including depth compatibility, alias and hazard checks. Register
bitfields remain hardware sized; reserved ZBUF bit 9 is interpreted only
with an explicitly selected eight-MiB backing. Four-MiB operation ignores
that bit as before. Readback staging is reserved once for the selected size.

The paraLLEl-GS state wrapper now sizes, writes and validates the existing
version-8/four-MiB or version-9/eight-MiB state representation before reading
registers. It uploads only changed VRAM runs, retaining the existing
unchanged-page/super-sample preservation. State snapshots still copy VRAM
because they outlive live renderer memory. The scalar register decoders
borrow raw words through fixed-size memcpy, without new staging buffers.

Private profiler builds exercise eight MiB; normal builds remain four MiB.
Synthetic Z32, Z24 and Z16S draws leave 32 samples in each physical bank
with eight MiB, versus 64 in the lower bank with four MiB. The Z24 case
first writes Z32 and then verifies that Z24 preserves its nonzero high
storage byte. Reversed bank ordering and repeated draws are also covered.
Immediate state round trips are byte exact, and an eight-MiB state loaded
into a fresh process restores both banks. Cold, list-only and warm cache
controls also preserve the resulting VRAM. Tested frame threads create no
compute/graphics pipelines or render passes, and counted core/build-ahead
heap allocations are zero. Driver allocations are outside that heap count.

Profiler-only atomic instrumentation counts pipeline results returned to
their owning programs; this is separate from build-ahead pipeline counts
and dynamic-ubershader sibling dispatches. It introduces no release-build
counter. Synthetic scanout here is 640x224: these tests establish memory,
depth and state handling, not the game's final 640x480 VESA mode. Full-suite
and idle ABBA timing acceptance are pending. No new option, startup latch,
GSdx support or complete game Z24 conversion is claimed by this checkpoint.

A private real-game AUTO-memory prototype also imports the previously
verified progressive USA fight state into the eight-MiB renderer, moving
the original Z16S buffer from page 150 to page 512. After 120 gameplay
frames, the saved state retains ZBUF `0x3A000200` and all five patched
scene templates; the upper 75 depth pages have changed from their imported
contents. The first and 120th RGB captures are byte identical to the
four-MiB progressive prototype. A separate 240-frame run also produces
640x480 images without duplicates or frame-thread pipeline creation.
This is one fight on lavapipe, using state import rather than a verified
startup latch. Additional 240-frame comparisons at 90 and 120 FPS report
the requested VESA cadence at both ends and produce identical first,
120th and 240th captures between four and eight MiB. All 150 colour pages
and all 75 relocated Z16S pages are also byte identical at each rate.
Neither rate duplicates frames or creates pipelines on frame threads.
These comparisons support unchanged camera/pose interpolation output in
this fight; they are not all-stage, long-session or MAX validation.

Further MAX audit identifies the file-backed zmax floats at `0x5F5174`
(262140) and `0x5F5178` (196604), read at `0x38DAD0`/`0x38DB04`.
The 196608 float built at `0x38DAC4` is the far plane, not another zmax.
VU1 also has a depth guard-band scale at `0x4FA7C0` (`0x380000FD`),
and VU0 initializes its own scale through `0x342E40`/`0x342E64`.
The matching microprogram listings test projected depth against this
guard band before FTOI4. Raising projection depth alone would therefore
change clipping. Effects include a 65000 comparison at `0x345B74`,
projected-depth-dependent sprite sizing and depth bias in the same path,
and separate 65000 immediate values including `0x3A214C`/`0x3A21F4`.
These are audit locations, not a validated MAX patch list or evidence
that changing only the ZBUF format increases useful scene precision.

A private cold-boot Z24 experiment multiplies the two projection zmax
floats by 256 and divides the VU0/VU1 guard-band scales by 256. Its first
version loses floor geometry: object packet construction also reads the
writable scale at `0x5F6940`, with a reset literal at `0x5F5708` used by
`0x341F28`/`0x342FA8`. Scaling those too restores the floor in the temple
fight. The resulting saved ZBUF is `0x31000200`; 241040 non-clear stored
depth values exceed 65535, with maximum 1093001 and all 256 lower-byte
values represented. This establishes additional pre-quantization precision
in that capture, not correctness of every effect. Original-depth AUTO
keeps the floor intact in the same cold-boot scenario.

Depth-dependent effect thresholds, sizing and bias remain a separate
audit. A private trampoline experiment uses the gap `0x000FDD00` to
`0x000FE000`, between the current pose state end and renderer patch code.
That gap is zero in the captured AUTO/90/120 states; this is limited
evidence, not a general code-cave reservation. Final integration needs an
explicit non-overlap assertion against both patch layouts and must not
reuse the isolated prototype's dummy DMA buffer inside renderer patch
code. None of these experimental MAX writes are enabled in normal builds.

MAX also affects the host native VU provider. Its original finite-vector
guard caps every component at 2^30. In an eight-frame MAX FX probe,
6800 mesh calls with larger projected Z all fell back, as did 1104
textured skinning calls. Keeping the original bounds on X/Y/W and on
non-projection vectors, while admitting projected Z through 2^38,
restores native acceptance to 6675/6800 and 966/1104 respectively.
Remaining fallback checks are retained. The counters use GDB and are
correctness evidence, not timing measurements. For the first captured
batch of each kind, the adjusted native computation matches the original
recompiler in all 1680 VU-register bytes and 16384 VU-memory bytes.
Frames 1 and 120 from a separate 120-frame MAX FX run are byte-identical
to the fallback reference, with no duplicate pictures or frame pipeline
creation. Synthetic power-of-two depth and rejection-boundary cases pass
in SIMD and scalar builds on x86, ARM64 and MinGW, plus ASan/UBSan.

The FPS matrix interpolator requires a separate audit. The captured MAX
matrix at 0x433440 has word 14 equal to 0x4F800A2C (4296300544), outside
its exponent range 100..158; all four captured AUTO camera matrices pass.
A private MAX-only overlay expands that range to 100..166 for Z lanes,
retaining the original range for other lanes. An independent integer MIPS
model checks 16384 register/branch/delay-slot vectors, including both
90/120 tables. The overlay stays installed and its general guard executes
in 240-frame 90/120 state-import runs: exact requested cadence, no dupes,
no frame pipeline creation. A narrower 120-frame probe at 120 Hz does not
observe the newly admitted exponent range, however. Thus the out-of-range
matrix word alone does not establish a gameplay interpolation failure;
outer change detection may bypass a static projection matrix. Camera
motion and a real enlarged-Z guard hit remain unverified. The overlay is
not in the shipped patch tables.

Idle synthetic ABBA comparisons of the PGS backend against ef07010c
cover cold, list-only, warm and fresh-state runs, 600 measured frames per
run after 120 warm-up frames. Both use identical profiler hooks and
lavapipe with four workers. Parent/candidate p50 and p99 ranges overlap;
no measured frame exceeds the 60/90/120-Hz budgets. Candidate maxima are
slightly higher in cold/warm runs (largest 2.485 ms versus 2.334 ms across
the corresponding parent controls), so this is not evidence of a speedup.
These are default-four-MiB synthetic results, not eight-MiB game timings.
A second ABBA batch updates both controls with the native-only checkpoint
31c78d28f, making that revision the exact parent. Its steady p50 values
span 1.316..1.353 ms for the candidate and 1.322..1.347 ms for the parent;
maxima reach 2.664 ms and 3.875 ms respectively, with zero measured budget
overruns. Tails and warm-up remain mixed; neither batch establishes a
speedup. Both batches are retained rather than selecting the faster one.
The complete suite run finishes with failures: many are TSan address-space
startup or Wine failures. Exact-parent controls also fail gldevice,
iopcore, iopglue and vkdevice; d3dshader has the same observed hash on
parent and candidate under working Wine. All 15 TSan startup failures pass
with ASLR disabled for each test process. GL/Vulkan observed log hashes
match the exact parent despite the failing stored oracles. The shared
stateext shell script has CRLF line endings; its candidate test passes
with only those line endings normalized in memory. The missing eestage
EE-memory fixture symbol is supplied and its suite passes. The transfer
suite passes all 20 controls when both cores come from matching CMake
objects, rather than a stale shared Makefile reference. These controls
explain the failures; the original full run still did not pass.

GSdx eight-MiB integration remains unfinished. The cache now has a
separate physical base alongside the unchanged fourteen-bit TEX0 image.
The surface prefix retains its original member offsets; its block shift
uses old padding. Target/source pool entries remain 1184/3472 bytes.
Readback and retirement keep upper-bank stamps separately, preserving
legacy row strides and borrowed views. Eight-MiB stores write directly
into the existing mapped destination with the expanded address helper;
PSMCT24/PSMZ24 preserve the unused byte. Four-MiB stores retain their old
transfer path. Wrapped target matching is limited to expanded surfaces;
legacy nonwrapped matching stays unchanged.

This checkpoint does not activate expanded GSdx rendering. Physical
lookup/creation arguments, upper-bank texture uploads, transfer addressing
and software row/JIT/page-list bounds still need integration. Merely
doubling allocation or decoding the extra ZBUF bit is insufficient.
The public Display Enhancements option and replacement of the old USA
no-interlacing hint patch remain pending that work and game validation.

The physical feedback suite performs 2620672 C / 2817280 C++ checks,
including all 512 possible Z pages in both banks and real boundary
crossings. Cache address tests check 41488 cases; readback tests check
2244 cases across eight colour/depth formats, bank/wrap boundaries,
padded pitches, byte preservation and restored-page consumption. A
retirement negative control using a single bank fails the new upper-bank
channel/stamp checks while its original 60000 cases still pass.
All 28 cache suites and 52 production MinGW/Apple syntax checks pass.
The shuffle fixture now initializes physical backing wherever it changes
TEX0; its 60000-draw C/C++ comparison passes on Linux, ARM64 and MinGW.

All 20 paired Vulkan picture/full-state comparisons at 1x/2x match the
control. Idle default-four-MiB ABBA timing against exact parent
6e8791da85006393d5d5f5af87457f68c3669338 covers cold, list-only, warm and
fresh-state lanes: 600 measured frames after 120 warm-up frames, identical
profiler instrumentation, lavapipe with four workers. Some candidate
medians and tails are higher (fresh-state medians about 0.584/0.585 ms
versus 0.578/0.583 ms). All measured runs have zero 60/90/120-Hz budget
overruns and zero steady pipeline creation calls. These mixed synthetic
results establish neither a speedup nor eight-MiB gameplay performance.

The complete checkpoint suite run records 262 passes and six failures.
The owned shuffle fixture is corrected and passes separately. The PGS
failure is a source-archive Git-reference lookup in grid_fold; the entire
PGS suite passes separately with a read-only exact-parent Git reference.
Exact-parent controls reproduce d3dshader,
gldevice, iopglue and vkdevice failures, with identical observed shader/
device hashes. The original complete run remains a failing run; separate
controls and follow-up checks must not be presented as an all-green run.

The fdfc5c700 checkpoint export omitted GSTCDrop.h and GSTCReadback.h.
Its complete research snapshot had those declarations, but its committed
tree did not build. Correction 469140ec0 restores the eight omitted lines.
A full source-archive comparison now matches every validated production
source, with only a trimmed trailing blank line in a test. A clean CMake
core build and the readback/retirement/address tests pass on that corrected
tree. The combined 0015-0016 mailbox includes the required correction.

Expanded source invalidation now avoids indexing the legacy 512-page
source map with an upper-bank page. It builds a 1024-page write bitmap,
walks the bounded source pool's unwrapped page rows and discards whole
overlapping sources, respecting shared channels and high-byte/nibble
masks. This conservative expanded path trades partial tile retention for
correct physical-bank invalidation. It allocates no new buffers. The old
four-MiB indexed and partial invalidation paths remain in place.
The regression covers every physical page, its opposite-bank alias and
three byte/nibble mask cases: 15360 assertions alongside the original
40000 C/C++ cases. Linux ASan/UBSan, ARM64 and MinGW pass. Restoring the
old code produces an ASan out-of-bounds read in drop_sources_at.

The isolated change builds from exact parent 469140ec0 and passes all 20
paired Vulkan image/full-state checks at 1x/2x against a matching CMake
whole-transfer reference. Idle four-MiB ABBA timing uses the same quiet
profiler object on both sides, 600 measured frames after 120 warm-up frames
in cold/list-only/warm/fresh-state lanes. Distributions overlap with mixed
tails; all measured runs have zero 60/90/120-Hz budget overruns and zero
steady pipeline creations. This is off-path synthetic evidence, not an
eight-MiB game-performance result.
The full run reports 263 suite passes and five failures. The D3D shader,
GL/Vulkan device hashes and IOP glue missing symbol reproduce the earlier
exact-parent controls. The fifth is gstransfer's attempt to link a Makefile
reference without Makefile objects in the CMake archive; the separate
matching-reference run passes all 20 controls. Skipped optional checks
remain recorded in the complete log. This is not an all-green full run.

Separate private hardware integration now completes the captured USA
AUTO fight in GSdx at true VESA 60/90/120 Hz. The harness sets the internal
VESA rate before state import, reapplies the selected FPS patches and
reads back the actual GS mode/frequency. Each run produces 240 post-import
images without duplicates. Audio counts are exactly 192000/128000/96000
samples at 48 kHz respectively; frames 1/120/240 match the corresponding
four-MiB control byte for byte. The saved GS state confirms wire version 9,
eight MiB and Z16S at page 512. Code Optimizations enabled also passes the
120-Hz image comparison and timing/audio checks; a parallel-gs run at that
setting has the same post-import cadence and sample count. Earlier runs
which only selected FPS Unlock without setting VESA timing are retained
as image comparisons, not cadence proofs.

The private MAX FX capture contains Z24 at page 512, values beyond 65535
and all 256 low-byte values. It retains scene RGB24 and the 16-bit shadow
format. GSdx still reports five render-thread pipeline builds and GPU
memory pressure in that capture, so that path is not ready to ship.
A separate bank-only ZBUF offset mask fix passes 55296 register checks in
both contexts on Linux/ARM64/MinGW; its old mask fails 6144 checks. A typed
invalidation experiment preserves a discarded expanded target's valid
pixels after merging pending CPU uploads. It passes overlapping Z32,
Z16S and repeated-bank probes; Z24's depth bits are correct in both banks,
but its unused-byte oracle still fails as it does on the parent renderer.
A mixed CPU/GPU probe confirms preserved depth while also exposing a
colour-coherency failure on both GSdx parent and prototype; parallel-gs
passes that probe. These findings remain separate from this isolated
source-invalidation commit. Software eight-MiB rendering, broader transfer
addressing, MAX FX warm-up and the public option/removal of the old USA
hint patch remain unfinished.
