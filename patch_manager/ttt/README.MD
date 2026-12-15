# Tekken Tag Tournament — ParaLLEl PS2 enhancements

Implementation baseline: commit 8395a2a077e4fbc56d77f103f9ba7a97cb196afe,
reviewed 13 December 2026. This describes the core's game patches. Each feature
requires its own executable, renderer and ownership checks.

## Memory overview

| Pool | Retail | Enabled | Current Tekken Tag use |
| --- | --- | --- | --- |
| EE RAM | 32 MiB | 128 MiB with TOOL System Memory | A 64 MiB eligible-sector cache plus metadata, with Expansion RAM Enhancements Auto. |
| IOP RAM | 2 MiB | 8 MiB with TOOL System Memory | Enlarged native file-read buffers on supported driver/kernel combinations. |
| GS local memory / EDRAM | 4 MiB | 8 MiB with an accepted progressive Display Enhancements profile | Storage for the selected rendering layout, including extended-bank depth in the expanded layouts. |

The UI spells capacities “MB”; these are binary MiB. TOOL exposes larger EE/IOP
memories. The game-specific patches must also pass their guards before using
them. GS backing is selected independently by Display Enhancements at boot.

## EE RAM: a 64 MiB data-sector cache

Select **System Memory = 128MB + 8MB IOP (TOOL)** and **Expansion RAM
Enhancements = Auto**. A recognized executable can then use 32,768 direct-mapped
slots, each holding one 2,048-byte sector payload: **64 MiB payload capacity**.

Successful ordinary reads populate eligible slots. Repeated eligible reads can
use stored payloads and avoid another backend request and its optical seek
path. First reads retain the ordinary drive path. Direct mapping means sectors
with the same slot index can replace each other; this is not permanent
residency for every previously loaded file.

Admission selects fighter, stage and other EE-loaded archive data. Movie,
music-stream and filler data are excluded so that they do not evict these
assets. The cache does not preload the whole disc or every fighter at startup.

Later executables use a verified 748-record archive table with EE ownership.
Japanese v1.20/v2.00 have a different table format without that column. Their
guarded loader marks sectors when an actual EE request is issued, before the
IOP starts it. An IOP/voice request does not gain eligibility merely by having
an archive record.

For the Korean DVD, the cache stores the 2,048-byte payload rather than the
whole 2,064-byte controller packet. The controller still constructs headers/EDC,
handles decryption and performs DMA bookkeeping. Raw CD and audio read modes
retain their original paths.

### EE reservation

Addresses are physical EE byte offsets; range ends are exclusive.

| Range | Owner |
| --- | --- |
| Below 0x02000000 | Original 32 MiB game allocation domain. |
| 0x02000000–0x02020000 | 128 KiB sector tags. |
| 0x02020000–0x06020000 | 64 MiB sector payloads. |
| 0x06020000–0x06021000 | Counters, early-Japanese ownership header and metadata space. |
| 0x06021000–0x06031000 | 64 KiB eligibility bitmap. |

The reservation totals **64 MiB + 196 KiB**, leaving approximately **31.81 MiB**
above it within the 128 MiB EE space. That remaining space is not consumed by
the sector cache.

Guarded startup changes retain the retail heap boundary and make the relevant
game GetMemorySize wrapper report 32 MiB, protecting the cache from general
game allocations. A separate TOOL compatibility patch supplies the retail main
stack base, 0x01F00000, with the original 1 MiB stack size. This is a BIOS startup
argument, not a forced live stack pointer. The game keeps its original allocation
domain while the cache owns its upper-RAM reservation.

## IOP RAM: larger file-read buffers

**Fast I/O = Auto** works with **Fast CD/DVD Access** enabled or disabled.
The ordinary large-file limit on supported disc images rises from 128
sectors (256 KiB) to 144 sectors (288 KiB), except on Japan 1.20, which
uses 136 sectors (272 KiB). Both fit the original driver buffers.

On recognized later driver layouts, TOOL memory plus an active EE cache can
also authorize **256-sector / 512 KiB file buffers**. The loader requests a
larger allocation from native IOP SYSMEM. The allocation grows by **1 MiB**,
providing **two dedicated 512 KiB banks**. Module, kernel, loader and allocated
extents must all match before those banks are redirected. An apparently unused
upper IOP address is not treated as an allocation.

Selecting TOOL alone does not guarantee the 512 KiB path. BIOS/kernel
compatibility and allocation success matter. An unsupported expanded layout
retains the ordinary supported path. Japan 1.20, Japan 2.00 and Korea use their
original bank allocations; they do not
inherit the later 512 KiB allocation proof.

These changes concern file reads. Audio-stream buffering and streaming RPC
semantics are unchanged. The entire 8 MiB IOP pool is not an asset cache.

## GS EDRAM: progressive targets, depth and shadows

An accepted **Display Enhancements** profile selects **8 MiB GS backing before
renderer construction**, independently of TOOL EE/IOP memory. It requires the
supported disc executable and **Vulkan or paraLLEl-GS**. Unsupported images,
renderers and external ELF overrides retain the original path. **OFF**, or
**Display Output Hint = Stock**, retains the original display and 4 MiB backing.

For both USA revisions, both European revisions and Japan v3:

| Tier | Main colour | Main depth | Fighter shadow |
| --- | --- | --- | --- |
| AUTO | PSMCT24 | PSMZ16S | Original 256×256 |
| AUTO (MAX) | PSMCT24 | PSMZ24 with matching projection-depth changes | Original 256×256 |
| AUTO (MAX FX) | PSMCT24 | Enhanced depth | 512×512; Japan v3 Cable uses 448×448 |

**Progressive (VESA)** renders 640×480. **Progressive (Cable)** renders 720×480
for these later profiles, with a 768-pixel storage stride. Cable has its own
memory constraints and independently verified layout.

In the documented USA/PAL 640-wide layout, colour occupies GS pages 0–149.
Depth begins at page 512, the **4 MiB boundary**: AUTO Z16S spans pages
512–591; MAX Z24 spans 512–661. The 512×512 shadow uses pages 210–273,
reusing retired original depth space below 4 MiB. These are swizzled storage
bounds; width × height × nominal bytes per pixel alone cannot prove safety.
Other regional/output layouts use their own verified addresses.

PSMCT24 already supplies 24-bit RGB. Existing HUD/menu textures occupy spare
high-byte storage, so switching to PSMCT32 would overwrite those owners.
MAX increases depth precision, including the projection changes needed before
integer quantization. MAX FX enlarges the fighter-shadow target. It does not
enlarge every bloom, reflection or effect texture.

Japanese v1.20/v2.00 use a distinct **640×480 progressive baseline** for all
enabled tiers, including Cable. Their depth uses the extended bank; their
original 256-square shadow remains. MAX depth/MAX FX upgrades are not
implemented for these profiles.

Korea retains its native **640×448 progressive** baseline for every enabled
tier. Colour, filtered-output, depth, shadow and texture owners retain their
original layout. Although the accepted profile selects 8 MiB backing, this
does not mean Korea relocates depth into the upper bank or receives MAX
depth/large-shadow upgrades.

Doubling GS storage does not double GPU throughput or select a general
internal-resolution multiplier. The benefits come from the specific display
layout and rendering changes.

## Other Tekken options

| Option | Current role |
| --- | --- |
| FPS Unlock | OFF, 60, 90 or 120 output. Higher-rate combat presentation uses interpolation while preserving retail logic cadence. |
| Graphics Enhancements | Guarded higher-resolution stage materials already resident in the game, with matching texture coordinates and wrapping. Disabled by default. |
| Code Optimizations | Native VU1 work, boot-image LZSS optimization, pose-interpolation acceleration and rendering-work batching where supported. Regional subsets differ. |
| Widescreen | Independently verified regional camera/display patches; separate from adding RAM. |

Graphics Enhancements is independent of TOOL, Display Enhancements and Code
Optimizations. It adds no texture uploads or extra GS allocation. Extra EDRAM
is not its enabling mechanism. Selected stage materials are remapped; it does
not replace every texture or the fighters.

Early Japanese Code Optimizations uses guarded LZSS optimization; native VU1
and stage batching are not enabled. Korean Code Optimizations supports guarded
native VU1, LZSS and higher-FPS native pose work; stage batching stays original.

**Real FPS research remains private and unqualified.** Production exposes no
Interpolation/Real selector. Partial timing fixes do not qualify the whole
game at native 50/60/90/120 simulation rates.

## Real FPS research ledger

Research checkpoint: 14 December 2026. This section documents private work;
it does not describe an available production feature. Preserve the existing
higher-FPS interpolation as the default. Do not expose **Unlocked FPS Type =
Interpolation / Real** until Real passes the complete qualification below.
The requested native simulation/output rates are **50, 60, 90 and 120 FPS**.
No Real selector, core installation or user-option change is delivered here.

Private evidence checkpoints: 1190 (original call order), 1194 (linear matrix
results), 1200 (normalized observations), 1215 (actual conditional cache
continuity) and 1218 (original-bytecode predicate). Capture payloads and private
diagnostic binaries are not part of this source documentation patch.

### Timing and regional scope

PAL50 and NTSC60 are starting points for investigation, not evidence of one
uniformly scaled timestep. A 300-to-250 constant can identify a particular
30/25-FPS duration or cadence; it cannot establish the timing of every system.
Research each executable independently. The eight identities below have
source inventory/mapping evidence, but they do not have equivalent Real FPS
runtime qualification.

Original-bytecode tests cover selected type-25 eligibility, completed-ramp
clearing, reaction construction and source/age flag predicates across all
eight releases. Early Japanese field offsets and branch-likely sequences
can differ. The source/age flag is not a generic fractional-animation reset.
Selected PAL descriptors, tables and compressed motion spans match their
NTSC counterparts; that does not prove a uniformly scaled PAL port. Regional
runtime, all move sets and all options remain open.

### Motion and input prototype

The private USA v2.00 prototype evaluates input, commands and matching on
each output. It does not put input back on a 50/60-Hz queue. Bounded fixtures
exercise fractional animation, 57 decoded pose channels, separately consumed
root motion, forward/reverse paths, blend/recovery transitions, timestamped
input history, cooldowns and script-event deduplication. Original trig and
original consumed root history determine movement; positions, RNG and state
are not aligned to a reference run to make comparisons pass.

Two owned reaction profiles have independently checked impulse integration.
The selected P0 reaction has scoped 50/60/90/120 evidence. Real-input phase
probes at 90 and 120 cover a reaction admitted with zero old-animation steps;
the original constructor still installs frame/age one while the fractional
origin resets. These are selected grounded fixtures, not complete collision,
physics, hitstop, throw, tag or move-set qualification. The coarse 50-FPS
endpoint fixture has no nonzero endpoint-correction coverage.

### Auxiliary timer, RNG and matrix findings

The original USA2 auxiliary update at `0x362C28` gates itself, evaluates
animation-dependent requests, services a zero timer, decrements a raw 16-bit
counter, then advances blend progress. Negative raw timer values wrap; they
are not clamped expiry sentinels. Constructor `0x362B38` resets timers even
when the requested state is unchanged. A state-zero request draws an odd
random delay from 1 through 255 before its state-equality early return.
Do not deduplicate these calls merely because the state did not change.

Uncorrected 60/120 captures show the same first zero at output 30 and the
same three-output state transition at both rates. The measured wall time
therefore changes with output rate. Call-level observations distinguish
actual constructor, RNG draw and reseed calls; a seed snapshot alone is
not a call count. This auxiliary state selects render data and supplies
matrix blend progress. Its full visual/gameplay identity remains unclassified.

A read-only observer preserved all seven existing simulation capture streams
and both complete fighter blocks. For 2,160 native60 and 4,320 high120 blend
pairs, an independent exact-rational, separate round-toward-zero multiply/add
model matches all **77,760** captured coefficients. Observed weights are only
0, 0.5 and 1; arbitrary weights, denormals, overflow and complete VU flags are
not qualified. Default CHOP configuration is source-pinned, but the live global
FPCR was not sampled. Nearest-rounding comparison includes signed-zero and
nonzero coefficient mismatches.

The helper subsequently orthonormalizes the basis. A linear-blend result
captured before that step is not the final persistent cache. The preceding
98-slot skeleton loop explicitly skips auxiliary slots 7 through 28.
Post-normalization captures preserve the earlier streams and matrix records.
A separate independent exact-rational binary32 round-toward-zero model of
normalization, projection and cross product also matches all 77,760 captured
post-normalization coefficients (private checkpoint 1225), with no unsupported
input in this corpus. The 6,480 matrices contain 1,143 distinct inputs. This
finite agreement does not qualify arbitrary PS2 divider behavior, degenerate
bases, denormals, overflow or complete VU flags. All seven altered models differ from the captured outputs: omitted first or
second normalization, omitted projection, reversed cross product, and nearest
rounding for square root, reciprocal or multiplication (private checkpoint
1226). This demonstrates sensitivity to those specific changes, not complete
arithmetic or hardware qualification. Matrix time integration is not enabled.
Five of seven tested in-place matrix slots retain their previous normalized
result. Slots 21/22 also pass through a separate matrix-adjustment routine.

That routine saves 64-byte matrices at actor offsets `0x8D10`/`0x8D50` into
frame-local storage, may modify them, and conditionally copies them back.
The common epilogue is not an unconditional copy-back point. In the owned
native60 fixture, actual S8 observations distinguish **189 copy-back calls**
from **51 skipped calls**. Both temporary matrices change in every observed
copy-back call. The resulting final state exactly matches the next output's
input for both slots, **238 adjacent comparisons per slot**. The added flag
observation preserves all nine prior streams (including the linear and
normalized matrix records), previous cache records apart from the new flag,
and both full fighter blocks. This is bounded cache continuity, not proof
that no other writer can ever reach these matrices.

The original S8 predicate is:

```text
actor B132 != 0 AND helper 36E160 != 0 AND descriptor bit 22 AND
(byte 2C == 0 OR (signed frame C4 >= byte 2D AND frame C4 >= byte 18 - 17))
```

An original-bytecode interpreter matches this independent predicate in
48,600 synthetic cases, with behavioral rejection of missing branch-likely
delay-slot and unsigned-comparison mutants. Helper-return and one bounded
FPR-load adapters are explicit; this is not execution of every helper body.

### Failed assumptions and next integration work

Preserved failed trials corrected these assumptions: integer target fields
were initially mixed into a float-nonzero count; in-place aliasing alone was
treated as persistent recurrence; pre-normalization results were compared
with later cache inputs; the common epilogue was labeled an unconditional
restore; and `SLT` followed by `XORI` was misread as an upper frame bound.
The corrected frame thresholds are lower bounds. Failed fixtures and refused
or budget-unrun captures are not counted as passes.

A proposed 1/1800-second integer component clock represents output steps
50/60/90/120 exactly as 36/30/20/15 quanta. Native NTSC ticks are 30 quanta.
A timer reaching zero exactly at an interval end must retain the original
check-before-decrement event order. At 50 FPS, one output can cross two
minimum-delay NTSC events, requiring bounded component event advancement.
A disconnected C89 planner now implements the integer timer slices without
calling RNG or writing game RAM. GCC and Clang strict-C89 ASan/UBSan tests each
pass all 65,536 native raw-counter values, independent event deadlines at all
four rates, exact-end deferral, two interior events/three slices, pause,
same-state reset and refusal controls. Eight compiled behavioral mutants per
compiler are assertion-rejected (private checkpoint 1223). This verifies timer
arithmetic only; PAL timing and native integration remain unqualified.
Intermediate cache advancement, orthonormalization and animation-dependent
adjustments must be resolved before changing timer and blend timing together. Scaling one global
timestep or the absolute blend weight does not establish equivalence. A
synthetic fixed 45-degree target gives a concrete counterexample: one native
half-weight step produces 22.5000 degrees, while two half-duration steps using
absolute ramp weights produce 27.8995 degrees. Two exponential-weight steps
produce 22.0566 degrees. These calculations use the independently checked
normalizer; they are synthetic integration counterexamples, not new gameplay
captures. Neither shortcut is accepted as the matrix time integration rule.

Remaining qualification includes game/round clocks; all movement, animation
and hitstop paths; airborne physics, collisions, throws and tags; input/event,
AI and RNG cadence; camera, particles, stage/floor rendering and UI; audio and
movies; every regional version; pause/reset/replay/load/save and option changes;
TOOL/GS memory combinations; and actual performance. Private fixed-rate host
ledgers are not production state serialization. Partial fixture proofs must
not be used to claim this checklist is complete. Interpolation stays the
production default and Real stays hidden while these items remain open.

## Regional identities

Expansion-cache and retail-stack profiles cover these eight executable
identities. Serial and executable CRC must agree.

| Release | Serial | CRC |
| --- | --- | --- |
| USA v1.00 | SLUS-20001 | E84C9242 |
| USA v2.00 | SLUS-20001 | 67454C1E |
| Europe v1.00 | SCES-50001 | 0DD8941C |
| Europe v2.00 | SCES-50001 | D07E8F35 |
| Japan v1.20 | SLPS-20015 | 40DA9BB8 |
| Japan v2.00 | SLPS-20015 | 844B58EE |
| Japan v3.00 | SLPS-20015 | 06979F19 |
| Korea | SCPS-56002 | D73A8856 |

### Korean 90 Hz camera replay

The Korean 90 Hz path reads the camera snapshot from the same
scratch address used by its producer. A zero camera delta keeps
the fallback needed during the transition into Practice. School
and Law Practice cold boots reached gameplay and matched the
control's sampled mode and cadence.

Save-state preflight recognizes complete legacy and current 90 Hz
images. A legacy save retains its original continuous patch
words after load. The Linux tests switched from a current save
to legacy and back in the same instance and verified the active
patch words after each of 16 outputs per switch. Both upstream
and the candidate retain the four-output Vulkan restore transient
observed at the School checkpoint.

Support for one feature does not imply every enhancement or tier. Unknown code,
archive tables, modules or ownership decline the corresponding enhanced path.

## Regression history and regional checks

Keep this section current when a rendering or timing regression is reproduced,
fixed or ruled out. Record the executable CRC, core revision, BIOS, renderer,
display mode, requested and observed rates, stage, reproduction steps and
evidence. Record the smallest verified result and any checks still open.
Keep cold boot and savestate resume results separate.

Use USA v2.00 (67454C1E) as the current high-FPS gameplay reference. Compare
adjacent output frames, especially the repeated simulation tick between two
new ticks. Check the floor, shadows, background characters, HUD and pause menu.
Compare movement over the same elapsed game time. A core-reported 120 Hz
confirms the output setting. Smooth animation also requires checking what
changes on those outputs.

For cross-region comparisons, start with the same Practice stage, fighters and
inputs. On the main menu, highlight Practice, hold L2 and tap R2 sixteen times
to select School (Daytime), then enter Practice. Verify the scene visually or
by stage ID. Allow for different boot and menu timings by revision. This route
reached the same stage on all eight revisions at 120 Hz. Retain the native-rate
run for the affected revision and the USA v2.00 reference at the requested rate.

### Earlier USA display work

The USA display work encountered missing floor coverage when progressive
output expanded the viewport from 448 to 480 rows. The retail floor culling
limits still used 448 rows. The correction and its captured control are
documented in [floor, VS borders and replay load ordering](DISPLAY_RESEARCH.md#follow-up-floor-vs-borders-and-replay-load-ordering).
Check that history when floor coverage regresses. The current USA v1.00
report reproduces in Stock display at 90 and 120 Hz and is still under
investigation.

### 15 December 2026 investigation

The installed Windows reference core reported revision `8eb8dd5f1f`.
Private diagnostic builds and patches below are identified separately.

| Revision | Symptom and current evidence |
| --- | --- |
| USA v2.00 | The School-stage 120 Hz reference retained the floor on adjacent sampled frames. A separate 120 Hz state-resume test completed 860 runs with the pause menu visible throughout the sampled paused frames. Keep both controls when changing regional FPS code. |
| USA v1.00 | The floor disappears on alternate sampled 120 Hz frames and also drops at 90 Hz. Native-rate samples on the same stage retain the floor. Missing graphics reproduced from a matched fight state on Vulkan and paraLLEl-GS, and the School-stage loss persisted with Stock display and separate graphics and code-optimization controls. At 120 Hz the measured simulation tick and phase sequence matched USA v2.00 over 281 outputs. |
| Japan v1.20 and v2.00 | The pause menu can disappear on reused ticks. A private fix retained the menu on both sampled School-stage routes. The Japan v2.00 user-state test restored 440 missing-menu phases across 925 numbered outputs. All 45 outputs in its unpaused window matched with the menu fix alone. |
| Japan v2.00 | Background characters blinked in consecutive School-stage captures. Both retail draw callbacks read flags at EE address `0x00698AF8`. The shipped FPS helper read `0x00698B08`, which contains the adjacent `EXIT` string. Correcting the two operands kept the crowd visible in the sampled private A/B. The combined private build loaded the user savestate and retained the pause fix. |
| Japan v2.00 | The cold-boot Namco logo appeared vertically compressed at 120 Hz. The separate private logo correction restored its intended vertical extent in the sampled startup. Keep a fresh BIOS boot in the visual checks. |
| Japan v3.00, Korea and Europe v1.00/v2.00 | All reached School (Daytime) at 120 Hz. These are matched-scene observations. Whole-game animation and savestate parity remain open. |

The USA v1.00 camera comparison reads `0x0009FF00` after relocating its
live camera, while the verified USA v2.00 comparison reads the saved camera
at `0x000A0000`. Changing the private USA v1.00 operand at `0x000F898C`
to read the saved camera restored a nonempty replay log on 275 of 281 sampled
outputs. USA v2.00 had the same count. The floor still dropped in sampled
frames with that correction, including with the guest pose path selected.
Keep the camera replay result and the unresolved floor fault separate.

On School (Daytime) at 120 Hz, USA v1.00 Path 3 captures retain the
stage texture draws across outputs 3379–3381 and 3431–3433, including
the dark-floor outputs 3380 and 3432. Both dark outputs add a 64×64
PSMT4 upload to GS block `0x3B40` and an 8×2 palette upload to
`0x3B48`. USA v2.00 also issues both uploads on output 3431 while
its floor stays visible. That output has the same 1,619 recorded
PSMT8 stage vertices using `0x3B40` as USA v1.00 output 3432.
Compare texture and palette upload order, payloads, and draw state
before changing these uploads. The packet counts alone leave their
effect on the floor unresolved.

The native-rate School (Daytime) control reached the stage on all eight
retail revisions with the FPS unlock disabled. Both European revisions
reported 50 Hz and all six other revisions reported 59.940055847 Hz
across the 12 samples per revision. The sampled floor remained visible.
The first European captures entered Arcade. Follow-up Cold Boot routes
reached School in Practice on both European revisions at 50 and
120 Hz. Both revisions retained the visible floor and Practice menu
in the sampled pairs. A later pause capture found the Practice menu in
80 consecutive output images per revision and rate, with unpaused
negative controls. This covers one stable paused interval per run.
Menu transitions and longer unpaused motion sequences remain open.

The combined early Japan pause, crowd, and progressive Namco logo
series loaded the supplied Japan v2.00 v4 state in a private Linux
build at 120 Hz. Both control and candidate passed FPS, display, and
heap restore checks and completed 925 frontend runs. The candidate
retained the menu on adjacent sampled paused outputs where the
control dropped it. The unpaused frame hashes differ with the crowd
fix enabled, so this run does not establish unpaused visual parity.
The resume test exercised the display guard. A separate cold-boot
comparison in Progressive (Cable) mode measured the red Namco logo
at 232×16 pixels before the fix and 232×31 pixels after it on both
early Japanese revisions. The USA v2.00 control matched all 16
sampled startup images byte for byte with the three fixes applied.
A separate USA v2.00 School Practice route completed 6,220 outputs
per run. All 48 sampled images matched through the VS screen,
stage entrance, and opening gameplay. A longer route completed
6,580 outputs per run and matched all 64 sampled images, including
16 consecutive outputs with the Practice menu visible. A follow-up
used the menu's Cancel command and resumed movement on the same
stage. All 48 sampled images matched, including 16 after the menu
closed.

A clean full-core build on upstream `5afb8ad6af67` also verified the
Japan v2.00 logo in paraLLEl-GS, after the Vulkan batching changes.
Across seven sampled startup frames, the red logo kept its 234-pixel
width and grew from 16 to 31–32 pixels tall. All seven USA v2.00
startup images matched exactly. A full-tree replay of the supplied
Japan v2.00 v4 state on Vulkan completed in both builds. The menu
was visible on 8 of 16 sampled paused outputs in the control and
all 16 with the fixes. Four of eight unpaused images matched. The
paraLLEl-GS comparison stopped when its control exceeded the
65-second watchdog, before a candidate run. The full-tree USA v2.00
slot 111 replay on Vulkan completed 860 runs with each build and
matched all 32 sampled RGB images, including 16 paused outputs and
eight after the menu closed.

The equivalent 120 Hz camera operands compute `0x0009EC50` for Japan v3.00,
`0x000A8A00` for Korea and `0x000A4320` for both Europe revisions.
These are decoded source addresses. Test the actual snapshot producer and
visual result on each revision before extending the USA v1.00 correction.

### Japan v3.00 unlocked geometry

The snapshot producer retained a floor row which replay already skipped.
The resulting 0x9000-byte mismatch sent the fighter replay through the
wrong history. Keep both paths aligned and point the camera guard at
the fixed snapshot. The School comparisons at 90 and 120 Hz removed
the sampled geometry spikes while retaining fighter replay. With FPS
unlock disabled, all 12 sampled frames matched the stock core.

The restore log can still decline interpolation near capacity during
the School transition. A same-core Vulkan savestate comparison showed
brief visual divergence after load in both stock and corrected builds.
Exact continuation and whole-game motion parity remain open.

### European v1.00 and v2.00 unlocked geometry

Both revisions had the same floor-row snapshot mismatch. Skip the
row in the producer as replay already does, and keep the relocated
camera guard pointed at the fixed history. The sampled character-select
and School fighter corruption was reduced at 90 and 120 Hz.

Both variants also completed the 60 Hz Arcade route. All 12 sampled
frames at native 50 Hz matched the respective stock core. The 120 Hz
Europe v1.00 image-count difference occurred before School, with equal
per-output image counts thereafter. These route checks leave complete
motion and savestate parity open.

### USA v1.00 unlocked floor

Keep the live floor matrices in place by bypassing their snapshot
producer, replay and restore branches together. Correct the relocated
camera guard's address at the same time. The School floor stayed
visible at the affected sampled outputs at 90 and 120 Hz. All 12
sampled native-rate frames matched the stock core.

This correction is specific to USA v1.00. The dark title and
character-select UI remain open, as do whole-game motion and
savestate parity.

### USA v1.00 unlocked menu DMA

The USA v1.00 FPS relocation also movedseven reads of the patch's
own DMA bookkeeping slots by -256 bytes. The paired stores at
`0xF8A30` and `0xF8A34` still use offsets 4 and 0 from the same
base register. Restore the seven read offsets in both unlocked
tables and keep the relocations for the game's actual queues.
This lets the FPS patch use its own recorded descriptors rather
than replaying packets selected by address or frame number.

With the published floor changes held constant, the seven-word
candidate restored 2785 Path 3 tags per decoded 120 Hz menu output
and 2782 per decoded 90 Hz output. All 19 saved title/menu RGB
hashes matched USA v2.00 at each unlocked rate. At native rate all
19 hashes matched the unmodified USA v1.00 control. The cold School
Practice route used Stock output and display enhancements OFF.
Longer routes and other display options are outside this capture.

### Korea 120 Hz interpolation

The Korea 120 Hz table now reads camera history from the same
snapshot and uses the same stationary-camera selector as 90 Hz.
The School Practice DMA trace recovered all 33 sampled fighter
position midpoints and the sampled joint rotations without changing
the recorded logic ticks or post-frame fighter matrices.

Pre-fix states at either unlocked rate retain their complete
original instruction image. The requested rate and all immutable
words must match. A full-source 120 Hz run switched from the current
image to an old checkpoint and back in the same instance, retaining
the correct words after each VSync.

### Korean unlock and the boot logo

Five snapshot restore stores belong to gameplay. During the Namco
scene (retail mode zero), their addresses can instead hold freshly
loaded texture packets. At 120 Hz with Fast I/O Off, those stores
overwrote a GIF IMAGE tag and texture data. The GIF parser then
queued an unintended SIGNAL and the original game waited for DMA
completion indefinitely.

The Korean 90/120 Hz tables skip those stores in mode zero and keep
their original branch and delay-slot behavior. A fresh build
reached School (Daytime) Practice at both rates with Fast I/O Off
and Auto. The test used the EE recompiler, stock display, Expansion
RAM Off, and Fast CD/DVD enabled.

Complete older Korean instruction images remain loadable at their
original requested rate. An existing checkpoint keeps its validated
code image. A fresh boot uses the guard. An in-match 120 Hz test
switched to a pre-guard checkpoint and back to the guarded checkpoint
and checked their instruction words after each VSync.

### School (Daytime) Practice pause verification

Build `2162df6` was tested on all eight retail revisions at their
native rate and at 120 Hz. Both European revisions used 50 Hz for
the native comparison. All 16 cases showed the in-game pause panel
on 16 consecutive paused outputs, with zero detections in each
16-output window before pausing and after resuming.

The route selected School (Daytime) using L2 and 16 R2 presses.
Tests used Vulkan at 1x, stock display, EE recompiler, Fast I/O Off,
Fast CD/DVD enabled, and Expansion RAM Off. This test covers pause
panel visibility in one stage. Crowd animation and motion cadence
require separate comparisons.

### Fast I/O and Fast CD/DVD Access

Fast I/O Auto enables the revision-specific large-file read limit on
supported disc images. Fast CD/DVD Access controls drive timing
independently. Fast I/O Off retains the 256-KiB limit.

A native-rate cold-boot matrix verified the actual IOP instructions with
both settings independently toggled on all eight retail revisions.
The test used retail RAM and Expansion RAM Off. This verifies option
independence and module limits. See the Theater tests below for the
separate in-engine ending transition.

## Configuration and states

For larger reads on stock RAM, select Fast I/O Auto. Fast CD/DVD Access
can stay off. For the EE cache, select TOOL and Expansion RAM Enhancements
Auto. The larger bank tier also needs Fast I/O Auto and a verified driver.
For enhanced progressive output and GS backing, select Display Enhancements
AUTO/MAX/MAX FX
and a progressive Display Output Hint, using Vulkan or paraLLEl-GS.
**Restart content after changing these boot options.**

Use compatible memory, expansion and display settings when loading states.
Cache tags, metadata and payload live in guest RAM and rewind with the state.
Loading checks ownership and executable identity rather than silently adopting
a conflicting live heap. Display states record their active mode; incompatible
layouts are rejected. Switching to another disc during an enhanced session
requires a content restart.

Cache hits prove avoided backend requests, not a universal loading-speed gain.
Cold reads, direct-map replacement, BIOS compatibility, the stage and host
storage/renderer affect the result. Existing verification covers bounded boots,
gameplay, state and synthetic-controller cases, not every release's complete
playthrough or every option combination.

## Implementation references

- [Cache ownership and state checks](REGIONAL_CACHE_RESEARCH.md)
- [Retail stack compatibility](RETAIL_STACK_RESEARCH.md)
- [Regional IOP file-read paths](REGIONAL_IO_RESEARCH.md)
- [GS layout and depth evidence](DISPLAY_RESEARCH.md)
- [Early Japanese display](EARLY_JAPAN_DISPLAY_RESEARCH.md)
- [Japan v3 display](JP3_DISPLAY_RESEARCH.md)
- [Korean feature/display limits](KOREA_FEATURES_RESEARCH.md)
- [Stage materials](TEXTURE_DETAIL_RESEARCH.md)

Current code and option text take precedence over older introductory paragraphs
in research journals. Entry points: memory_profiles.h, expansion_ram.h,
cache_heap.h, retail_stack.h, fast_io*.h, ../patch_manager.c,
../../pcsx2/CDVD/CDVD.c, ../../pcsx2/VMManager.c and
../../libretro/libretro_core_options.h.

## Early Japanese FPS unlock with SCPH-10000

Japan 1.20 (40DA9BB8) and Japan 2.00 (844B58EE) now recognize the
audited SCPH-10000 EELOAD startup as a complete alternative loader layout.
Previously, requesting 120 FPS with that BIOS could fail the boot-owner
fingerprint and leave the core at 60 FPS. Mixed loader layouts still refuse;
the exact startup tail, game allocation pairs, hooks and unused arena checks
remain mandatory. No extra allocation or memory copy is introduced.

A private fresh-boot Japan 2.00 comparison with the same SCPH-10000 BIOS,
requested 120 FPS, TOOL memory and Vulkan/Lavapipe completed 3000 outputs
per case. Parent reported AV 60 and no FPS owner, with an explicit boot-owner
refusal; fixed reported AV 120 and owner 844B58EE/HZ 120. Linux GCC/Clang
sanitizer tests cover both Japanese executable profiles and both loader
layouts, including all 256 combinations of the eight differing words,
startup-tail faults and existing immutable/state/display controls.

This is compatibility for the existing FPS unlock. It does not expose a new
Real FPS mode or establish simulation/gameplay equivalence at 120 Hz, unique
120 Hz pictures, the Japan VS-screen residue fix, a full playthrough or every
BIOS combination. Restart content after changing boot options. No installed
core, options, BIOS, disc or save files were changed by this qualification.

## Japan 2.00 progressive VS-screen bands

The guarded Japan 2.00 (844B58EE) progressive display path clears the unused
top/bottom VS bands through its original sprite builder before the original
filter call. This removes the character-select residue outside the 448-row
VS artwork. The original filter, central artwork and normal display-off path
are preserved; no full framebuffer copy or allocation is added.

The complete ABI fingerprint now has 360 words. The boot verifier capacity
is raised from 256 to 512, with the same CRC, exact-word and unambiguous
file-backed load-mapping checks. Its bounded seen bitmap grows by 32 bytes.
The test suite checks every actual display profile fits, plus 360/511/512
acceptance, 513 rejection, upper-word faults and malformed mappings.

A same-input fresh-boot Japan 2.00 Vulkan/Lavapipe comparison completed 2000
outputs per case at AV60. At outputs 1800 and 1900, only raster rows 463-478
changed: all 448 artwork rows (15-462, 860160 RGB bytes) were bit-identical,
and the area outside that artwork was black. Logical GS rectangle coordinates
and actual sampled pixel rows are distinct; the original instruction model
does not claim driver rasterization proof. Six lossless images and raw logs
were retained in execution evidence before RAM-only products were removed.

GCC/Clang sanitizer tests cover actual ELF verification, display ownership,
packet/ABI and refusal behavior; finite Python instruction corruptions are
distinct from compiled mutants. Original retail-word and assembled-UI checks
are retained. This bounded Vulkan case does not qualify every renderer,
stage, BIOS, playthrough or Real FPS simulation mode. No installed core,
options, media or save files were changed.

### Practice damage and combo text on Japan 1.20 and 2.00

At 120 Hz the early Japanese games submit the Practice damage text on
logic ticks. The next output can have an empty text bank, so the readout
looks dim or flickers even when the main HUD stays visible. Check the
text itself on consecutive outputs. A stable pause panel, changing
frame hashes and a 120 Hz AV rate cannot establish text cadence.

The extension observes the original formatter call and draws the two
totals, last hit and active combo readout only in Practice mode 0x80004
with a matching context two ticks old, the expected phase, and an empty
selected bank. The original handler still owns the counters. Japan 1.20
decrements a GP-relative countdown in that handler. Calling it again
would shorten the combo display. Japan 2.00 reads the counter from the
Practice record instead. The extra draws leave both counters alone.

The original payload and state layout stay in place. The code at
0xE6000 is linked separately. Rebuild both images with early_pose/build.py.
On restore, validate the original image, menu and crowd variants, all
hooks, and the extension before changing guest memory. A complete older
120 Hz image with unused extension space can acquire the redraw. A
partial installation must fail. Restoring a current image must preserve
the live formatter capture. Native and 90 Hz do not install the redraw.

Regression route on the mural stage (hold L2 and press R2 15 times at
Practice) used a two-hit, eight-damage combo, pause and resume. Compare
the 64-byte Practice record and combo timer for 901 outputs per revision
and check consecutive readout images before and after pause. Also replay
the older Japan 2.00 120 Hz save with progressive cable display and
compare all 24 sampled frames around pause. This test covers the damage
and combo readouts, not every conditional indicator or every stage.

### Practice Freestyle label on Japan 1.20 and 2.00

Check the bottom-left FREESTYLE label separately from the top damage
readout. The label could disappear on alternating 120 Hz outputs even
when the damage text and pause panel were stable. The retail option-zero
getter reads Practice context byte 141 on 1.20 and 149 on 2.00. Only a
zero value selects this string. The redraw uses the original formatter
and its original arguments, without running the Practice handler twice.

For the matched test hold L2 on Practice, press R2 15 times, perform the
same two-hit combo and pause and resume. Across both revisions the label
was visible on all 64 sampled active outputs. All 32 paused thumbnails
were unchanged. Differences in the 220 by 110 thumbnails stayed within
x 4–59 and y 99–105. The 901 sampled Practice records and combo timers
per revision matched the earlier damage-only build. This test covers
Freestyle, not the other Practice modes.

States containing the previous complete redraw keep that code until a
fresh boot because they can have live return addresses in the old image.
Start a new session to use the new label redraw. Partial images fail
validation. USA 2.00 uses a separate path.

### Fast I/O and in-engine Theater endings

With Fast I/O Auto, skip the LOADING... formatter and its presentation
countdown on the character-ending route. This uses the regular EE patch
boundary and the same reconciliation after a state load. The guard checks
the disc profile, screen 13, phase 1, all 29 instruction words and the
complete format string. The branch delay slot clears the countdown before
the original decrement. The retail callback still runs. Restore the original
pair outside that phase or with Fast I/O Off. Leave VS introductions and
the prerecorded movie player alone.

Regression route on USA 2.00 at 120 Hz, Progressive (Cable), AUTO (MAX FX),
TOOL memory and Fast CD/DVD disabled: load the Theater-highlighted main
menu checkpoint, enter Theater, move left then down and select Jun at
output 100. Compare every output from selection to the first visible
scene and compare the following 635 pictures and six stereo audio windows.
The prompt-only change moves the first scene from output 566 to 562.
The remaining black interval is real loading and setup time. Do not count
the disappearance of the text as instantaneous I/O. The eight-profile
host checks exercise the guarded instructions, restoration and refusals.
Only USA 2.00 has this runtime ending comparison. The runtime build
used 4259a7e plus this change, before the separate scanout refactor.

### Early Japan pause regression with Progressive (Cable) and MAX FX

Always repeat School (Daytime) with both Stock and Progressive (Cable).
On 4259a7e, the Cable AUTO (MAX FX) comparison from cold boot had a
continuous Practice menu in all eight native-rate cases and six of eight
120 Hz cases. Japan 1.20 and 2.00 at 120 Hz each showed the menu in
only 8 of 16 adjacent paused outputs. The original Stock check missed it.
Use the same fighter inputs and hold L2 with 16 separate R2 presses at
Practice. Check the stage visually. Korea returned 640x448, early Japan
640x480 and the other five revisions 720x480 in this configuration.

These enhanced lists contain two font uploads with an intervening packet
span. The old three-entry replay rejected the six-entry layout. Preserve
the prior bank through the reused tick and validate its fingerprint,
both uploads, offsets, tick, bank and empty destination before replay.
Both affected discs on the instrumented build with the new shim retained
the panel on 16/16 outputs. The eight previously visible paused images
and all 32 before/after images per disc were byte-identical to baseline.
Start a fresh session to install the new shim. States with the complete
previous shim retain it because a saved return address may still point
inside it. USA 2.00 uses a different path.

### Fast I/O timing for Theater ending reads

The ending loader now shortens actual drive waits as well as bypassing
the loading prompt. Enable Fast I/O Auto with a disc image. No expansion
memory is required by the read scheduler. The eight retail profiles use
their own screen, phase and instruction checks. Only the setup phase and
its successor are eligible. The drive checks the current game, data mode,
request length and the entire sector range against TEKKEN.BIN. It still
reads each block and completes DMA before issuing the separate completion
interrupt. The shortened interval is 128 IOP cycles. Fast CD/DVD does
not scale it or the 1024-cycle command completion delay. Unrelated reads
keep the ordinary drive policy. A state load drops transient eligibility
for a pending command and the next eligible command checks the file again.

On the USA 2.00 Jun route above, the first visible frame with Auto was
output 178 with Fast CD/DVD both disabled and enabled, 0.65 seconds after
selection. Off reached 566 and 257 respectively. All overlapping scene
pictures and six aligned stereo audio windows matched each control.
This is a shorter transition with no loading text, not zero loading time.
The game still computes three setup histories before playback. Do not
skip those calculations based on a matching first picture alone.
Other revisions have profile tests, not equivalent ending captures.
The runtime comparison used 1c64d19 plus the read changes before the
separate CRTC refactor. The drive helpers were moved into an included
header for the same-source host tests.

### Japan 3.00 boot logo and regional regression checks

The Japanese 3.00 logo builder halves both sprite Y coordinates itself.
Its direct packet uses field origins even with progressive scanout. Remove
the two shifts and recenter both edges for the three enhanced modes. Keep
the original interlaced path. Verify the whole JP3 fingerprint array
instead of the old hard-coded 109-word prefix. A saved enhanced installation
must contain the complete retail or complete corrected logo quartet.
Upgrade the retail quartet only after all other resume checks succeed.

On 315d18e plus the JP3 change, SCPH-10000 Cable AUTO (MAX FX), Fast I/O
Auto, stock memory, the 720x480 red logo bounds changed from 234x16 to
234x31 at native and 120 Hz, matching both US revisions. The 16 School
frames before pause, 16 paused and 16 resumed were byte-identical to the
parent at both rates. Keep the startup capture separate from the VS and
gameplay checks.

On 315d18e, Fast I/O off, all eight School routes at native and 120 Hz
showed the panel on 16/16 paused images and 0/32 surrounding images each.
That check does not prove continuous motion. After resume the two PAL
builds and Korea had missed intermediate positions in the 120 Hz trace.
Fast I/O Auto also stalled at character selection on Japan 1.20 at 120 Hz
in this route. Keep those cases open independently of the JP3 logo.

### USA 2.00 Theater regression on 315d18e

Load the USA 2.00 menu state at 120 Hz, enter Theater, wrap left and move
down for Jun, or move left once more for Julia. Confirm at output 100.
Fast I/O Auto skipped the text and displayed Jun at output 178 and Julia
at 184 with either Fast CD/DVD setting. Off reached 566/592 respectively
with Fast CD/DVD disabled and 257/263 with it enabled. Compare from the
first visible picture through control output 1200. All corresponding
picture hashes and six aligned 24,000-frame stereo windows per pair
matched. The black transition still lasts 650/700 ms. This test covers
in-engine endings, not the prerecorded movies or VS presentation.

### Japan 1.20 character selection with Fast I/O

On SCPH-10000, stock RAM, Cable AUTO (MAX FX) and 120 Hz, selecting
Xiaoyu and Yoshimitsu with 144-sector reads left all 48 sampled frames
on the same character-select image. The same route with 128 or 136
sectors reached School. Limit only CRC 40DA9BB8 to 136 sectors under
Auto. The original 128-sector and previous 144-sector pairs remain
recognized for state changes. Reject mixed pairs.

At both 60 and 120 Hz with Fast CD/DVD Access on and off, the 136-sector
build reached School, displayed the pause menu for all 16 paused samples,
and showed it on none of the 32 surrounding samples. With drive timing
at normal speed, wait for the intro and READY to finish before sending
the corresponding inputs. This test does not identify a driver overrun.

### Europe 1.00 and 2.00 motion history

At 120 Hz, several displayed frames can share one 50 Hz game tick.
The packed pose loop copied the current endpoint into previous history
on the first hold. Later outputs then interpolated between identical
positions. Skipping every history write also fails because history goes
stale. Read the scheduler decision at 0xFFF30 once before the loop and
run the history store only when simulation will advance. Both paths
continue at 0xF8D08. This change is confined to the six unlocked PAL
tables. Native 50 Hz and all NTSC tables retain their original code.

Test in School daytime Practice with Cable AUTO (MAX FX). Compare both
fighters at the first SPR1 submission against the previous and current
tick endpoints at the recorded phase. Check GIF and VIF1 submissions
as well. A moving background can make every output hash unique even
when a fighter snaps to the next tick too soon.

Across 71 outputs per revision and rate (50, 60, 90 and 120 Hz), the
largest measured root error was below 0.00013 game units, down from
23.5 at 120 Hz. The sampled joint angle error stayed below 0.001 degree.
All 71 post-frame endpoints matched the old captures at 50 and 120 Hz.
The pause panel was visible in all 16 paused samples and absent in the
32 surrounding samples in each run. These checks cover this Practice
route and the sampled transforms only.

### Korean Practice motion with a stationary camera

The Korean selector treats zero camera translation as a transition.
This protects character selection but also suppresses fighter interpolation
when the camera stops during Practice. At 90 and 120 Hz, keep the rotation
cut test and the nonzero translation thresholds. Only for mode 0x00080004
at 0x5F2420, let positive zero continue to the usual countdown instead
of restarting it. Preserve the earlier six-word selector on restore when
the complete previous image matches. Cold boot to use the new selector.

In School daytime Practice at 120 Hz, the previous selector restarted
the cut countdown at output 4271 despite identical live and saved camera
matrices. Both fighters missed their midpoints at 4271 and 4273. The
largest position error fell from 6 to zero with all 71 post-frame pose
records unchanged. At 90 Hz the maximum error was below 0.00005. The
pause panel appeared in all 16 paused samples and none of the 32 adjacent
samples at each rate. These measurements cover the sampled fighters and
Practice route, not every camera transition.

At 120 Hz, load a School checkpoint made on fc2b331 into the new core
and switch back to a checkpoint made by the new core 16 outputs later.
The old and new selector words survived their respective VSync updates,
the DMA guards stayed installed and the game tick continued advancing.
This checks patch selection on restore, not full emulator determinism.

### Combined regional regression check on 96dd52a

Cold boot USA 1.00 and 2.00, Japan 1.20, 2.00 and 3.00, Europe 1.00
and 2.00, and Korea at native rate (50 Hz in Europe, 60 elsewhere)
and 120 Hz. Use Vulkan at 1x, Progressive (Cable), AUTO (MAX FX),
Expansion RAM Off and Fast I/O Off. For School daytime, highlight
Practice, hold L2 and press R2 sixteen times. Check the stage and
fighters visually before comparing frames. Use the same Xiaoyu and
Yoshimitsu selection in each run.

* All 16 runs showed the pause panel in 16 consecutive paused outputs
  and none of the 16 before or 16 after. Inspect the floor and HUD in
  each window. At 120 Hz no pixel in the sampled crowd, spectator,
  floor, damage or Practice label regions exceeded the alternating
  threshold. Compare the absolute mean signed alternating frame
  difference with mean absolute two-frame motion, using the largest
  RGB channel for each and a threshold of 40 levels above that motion.
  Native windows had at most one flagged pixel per region.
* Record 71 consecutive outputs around movement. Compare each fighter's
  root and one joint at the first SPR1 submission against the phase
  between adjacent logic poses. Check for matching GIF and VIF1 samples.
  Root error stayed below 0.00013 game units and angular error below
  0.035 degree. USA 2.00 matched all 96 sampled frame hashes and all
  measured movement samples from 315d18e across both rates.
* Check the boot logo separately. Start sampling by output 80 at native
  rate. For Europe, advance the language menu before looking for the
  logo. All 16 runs included a red wordmark 231 to 234 pixels wide and
  31 high at 1x. Do not compare only fixed frame numbers across regions.
* The Japan 2.00 paused arcade checkpoint (SHA-256 prefix e17a3adc)
  was replayed at 120 Hz. The panel was present at outputs 824–831,
  absent at 864–871 and present again at 901–908 after the second
  Start press. All 24 RGB hashes matched the earlier corrected replay.

These are sampled checks on the specified routes. They do not measure
real-time delivery on the host display or cover every stage and renderer.
