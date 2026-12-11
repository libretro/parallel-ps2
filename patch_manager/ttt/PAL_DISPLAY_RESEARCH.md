# PAL progressive display reimplementation

Current Cable output is 720x480 with FBW=12 and 200 file-backed fingerprints.
The 640-wide Cable measurements below describe the initial implementation;
see DISPLAY_RESEARCH.md, Cable 720x480 follow-up, for the current layout.
VESA remains 640x480.

This replaces the five-write serial-only PAL entry in libretro/patches.c;
it does not relabel that old entry as progressive output. Supported discs
are SCES-50001 v1.00 (CRC 0DD8941C) and v2.00 (CRC D07E8F35). Both have
identical original words at the 111 checked display/quality locations.
Other executables remain unsupported by this display profile.

The boot verifier reads the ELF identity once, selects its exact CRC
profile, and checks file-backed MIPS/load mappings and all original words.
The boot filename must also match the selected region. Only then can it
allocate eight-MiB GS backing and latch the display mode. Unknown images,
external ELF overrides and unsupported renderers retain the stock path.
No ELF identity globals are published by this probe.

## Actual output and geometry

Stock PAL captures show SetGsCrt mode 3, INT=1, DISPLAY 640x512 and
50000-mHz cadence. The startup draw-environment argument is still 224,
and the checked scene clip templates contain 448-line bounds. Therefore
the display environment's 512 lines must not be used by itself as proof
of a full 512-line scene render.

The new paths explicitly select INT=0 and either mode 0x50 (cable DTV
480p) or 0x1A (VESA). They build full 640x480 draw/display environments,
479-line scissor bounds and the 0x7100 vertical origin. Main colour stays
PSMCT24, preserving HUD textures in its unused byte. MAX retains the USA
depth refinement and effect-bias changes. MAX FX adds 512x512 PSMCT16S
shadows. The floor bounds, VS border clears, field-copy removal and replay
sound-bank guard are retargeted to the actual PAL routines and data.

Both active display circuits' registers are captured, not inferred from a
frontend deinterlacing setting. Progressive PMODE is 0x66, so only RC2 is
enabled; SMODE2 is 2 (INT=0, FFMD=1). FFMD does not make an INT=0 scanout
interlaced. Captures confirm 640x480 and 60000 mHz on both renderers.

PAL adds 16 CRTC clocks to the SDK's display origin in the tested default
screen adjustment: Stock DX=672 versus PAL base 656; cable DX=328 versus
base 312; VESA DX=292 versus base 276. This existing adjustment is retained,
not silently subtracted to make the registers equal to USA. DY is 35 for
cable and 34 for VESA. Cable's 720-wide timing envelope does not require a
720-wide render buffer: the actual framebuffer remains 640 pixels wide.

## Shadow allocation and sampler consistency

The original PAL Z16S allocation starts at page 220, rather than USA page
210. The expanded depth buffer moves to the upper GS bank. MAX FX's
512-square shadow occupies retired pages 220..283, within the original
220..299 Z range. Its FRAME.FBP is 220 and TEX0.TBP0 must be 220*32=7040.
The texture constructor therefore needs ORI 0x34E71B80, not USA's
0x34E71A40. Copying that USA constant would sample a different buffer.

The regression fixture explicitly fails with the mismatched sampler and
passes with the corrected address. The live Vulkan and paraLLEl-GS cold fight captures record
the 512-wide PSMCT16S target and matching 512-square texture descriptor.
The renderer's retained packet history is not a complete draw trace; a
post-load capture can lack a TEX0 write already established earlier.

## Entry and recurring ownership

Display initialization is applied as typed writes at actual ELF entry,
through the CPU-owned host boot hook. This must run even when an early
autoload already published the same serial/CRC: ordinary pnach lists are
rebuilt while the entry block compiles, and relying only on the cached
identity-change event loses the initialization in that case.

The recurring callback applies only the 16 field-copy suppression words,
not the initialization tables or mutable framebuffer templates. It validates
all bounds before writes and skips unchanged words. Display OFF uses the
original callback path. Pre-entry snapshots retain original game code until
actual entry; immutable live-game upgrades are not run while merely loading.
Tests cover early-loading save/restore, initialized-game restore, idempotent
writes and preservation of a mutable template across recurring callbacks.

## State and validation boundaries

Cable/VESA quality tags remain distinct. A saved running ELF must also
match the boot-selected display CRC before EE or IOP RAM restoration.
This prevents same-sized PAL revisions or USA/PAL states from borrowing
one another's display tables. BIOS backups remain usable for rollback.
Unpublished prototype MAX FX states with the wrong sampler are rejected.
Stock PAL states require Stock output or Display Enhancements OFF; they
are not silently converted into enlarged progressive states.

Validation covers both PAL revisions, both renderers, all quality modes,
Stock/OFF, exact CRT registers, actual state loads and rejection with the
32-MiB EE image preserved. A scripted run reaches language selection,
character selection, VS and a snow-stage fight. ELF fixtures cover a
single identity read, profile selection, duplicate/unknown profiles,
malformed maps and unchanged identity globals. C89/C++/sanitizer,
MinGW/Wine and Apple compile checks cover the touched interfaces. Hardware
register decoding confirms DTV/VESA on both SCPH-39001 and SCPH-10000 BIOSes.
TOOL-mode cold/autoload cases compose with the existing EE cache, bounded
retail heap and Fast I/O configuration for both PAL revisions.

The progressive PAL output is 60 Hz rather than Stock's 50 Hz. This work
does not enable the separate regional 90/120-FPS or native-optimization
options; those still need their own per-build port and validation.
Endings, long A/V playback and every stage have not been exhaustively
tested. No performance or complete-playthrough claim is made.

No payload copy or staging was introduced or removed. The existing bounded
ELF reader remains a boot-only buffer, with one full identity pass across
all profiles rather than one per candidate. Existing GS and DMA snapshots
remain necessary for their original ownership/lifetime contracts.

## Preserve PAL movie rows

Both European revisions render the sampled stock fights with a 640x448
scene scissor, but all three MPEG-2 streams are 640x512. The 480-line
progressive movie constructor cropped their final 32 rows. Retain the
512-line movie display descriptor and let the verified PAL enhancement
opt into an uncropped 512-line frontend raster in both renderers. Cable
movies are 720x512, VESA movies 640x512. The 480-line gameplay raster and
its existing layout remain unchanged. This is an emulator scanout
enhancement, not a claim that the BIOS supplies working 576p timings.

Stock, OFF, USA and other titles retain their original scanout bounds.
The full-row override requires progressive VESA/component scanout and an
enabled 512-line display circuit. No movie pixel staging/copy or new
allocation was added; the renderer reads the existing movie surface.
The bounded GS and state snapshots remain for their existing ownership.
Old PAL enhanced states containing the 480-line movie constructor are
rejected by immutable resume validation; restart the content to create
new states with the full-row constructor.
