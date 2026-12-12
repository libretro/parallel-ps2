# Ridge Racer V enhancements

The display profile is restricted to these independently checked executables:

| Region | Serial | CRC |
| --- | --- | --- |
| Japan | SLPS-20001 | 4F9C7FCF |
| US | SLUS-20002 | 06AD9CA0 |
| PAL | SCES-50000 | 5BBC2F40 |

The disc is probed before constructing the renderer. The original flip
instructions and half-line branch must also match; an unknown pressing
keeps its native display. No Tekken addresses or buffer layouts are used.

## Display options

`OFF` retains the native interlaced display. `AUTO` follows the same Video >
Display Output Hint used by Tekken Tag. Stock retains native output;
Progressive (VESA) selects 640x480 and Progressive (Cable) selects 720x480.
The progressive profile requires paraLLEl-GS. `AUTO (MAX)` also increases
depth precision. Both require a content restart. PAL retains its original
50-Hz cadence unless the separate PAL 60fps option is selected.

The stock main scene is 640x224 per field, using PSMCT32 colour and
PSMZ24 depth. The enhanced main scene is rasterized at the selected full
480-line resolution. AUTO retains Z24; MAX uses PSMZ32 with 28 useful
depth bits recovered from the game's packed FTOI4 path. Colour remains
PSMCT32, including alpha. A 32-bit depth storage format does not create
32 bits of source precision.

The renderer reserves eight MiB of private GS storage at boot. It leaves
the guest's registers, queued vertices and texture addresses native and
derives the enlarged views when assembling primitives. Native-layout
colour and Z24 views preserve byte-wise framebuffer effects and the menu
silhouette's auxiliary depth layout. Z24 materialization preserves the
high-byte texture atlas. Cable's wrapped depth pages are retained in a
boot-allocated 224-KiB GPU spill buffer while a native colour view uses
those pages; restoration is GPU-to-GPU, including before state reads.
No per-frame CPU framebuffer readback is used for these views.

Indexed UI sprites retain their UV mapping but are bounded against the
texels visible in the native scissor. This prevents enlarged, half-line
endpoints from reading neighboring atlas rows, including the stray
red/white streak below the speedometer. Stock red HUD separators remain.

## Graphics and PAL 60fps

Graphics Enhancements selects a separate AA1 patch group, containing two
native GIF-tag builder immediates per executable. These change only
PRIM.AA1 in an intro builder and a menu mesh builder. Disabling the option
selects the original instructions. AA1 coverage is implemented by paraLLEl-GS and Software;
setting the native flag does not itself implement GSdx hardware AA1.
Japan and US retain their existing graphics additions. PAL currently
receives character AA1 without an unverified port of those additions.

`lrps2_patch_manager_aa1` selects the AA1 group with one shared policy:
Graphics Enhancements enabled and AA1 suppression disabled. Suppression
selects the same original words as Graphics Enhancements OFF. The current
frontend supplies no suppression and offers no separate AA1 option. This
keeps future upscaler integration independent of the other graphics writes.
It does not yet provide immediate runtime suppression of already-built
model packets; that requires the corresponding draw-time policy.

The full intro opaque-body and hair paths are still being audited. An
AA1 bit in a builder is insufficient proof that every character draw uses
it. Captured menu passes also use FBA and source alpha below 128, which
affect the native coverage rules. These states must be retained when
adding GSdx AA1; no general alpha or opacity replacement is applied.

PAL 60fps uses a 1/60 race/replay step and a 5/6 scheduler for the original
50-Hz rules, timers, input and replay storage. Menus retain their original
cadence. Its shorter frame budget requires an EE clock floor of 130%; a
higher user-selected clock is retained, and disabling the option removes
the floor. Native race checks at both outputs and both display levels
advance 50 game-time ticks and deliver 48,000 audio frames over 60
displayed frames.

## States and generated code

State-extension version 4 records width, enhancement level and executable
CRC alongside the existing Tekken display-mode tag. Both earlier version-3
formats remain readable, distinguished by their payload lengths.
Incompatible layouts are rejected before changing emulator state.
Legacy/native states require OFF; switching width, depth layout or region
requires a matching state or a fresh boot. Queued guest registers and
vertices remain in their native representation so state replay and
runahead do not apply the transform twice.

`display_boot/build.py`, `pal_fps/build.py` and `mirror/build.py` generate
the checked-in headers. The first two need little-endian MIPS binutils;
the last needs the GLSL/SPIR-V tools. Their `--check` mode verifies that
the committed headers match their sources. No disc content is included.

`tests/patchmanager` checks region recognition, native and derived address
layouts, emitted PAL scheduling code, AA1 tag bits and UI sampling bounds.
`tests/rr5mirror` executes the colour/depth mirror kernel and Cable spill
transfers on Vulkan and checks all eight MiB, including untouched bytes.
`tests/stateext` covers layout compatibility and older state extensions.
