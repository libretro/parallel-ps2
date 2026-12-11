# Earlier USA executable display profile

Current Cable output is 720x480 with FBW=12 and 200 file-backed fingerprints.
The 640-wide Cable measurements below describe the initial implementation;
see DISPLAY_RESEARCH.md, Cable 720x480 follow-up, for the current layout.
VESA remains 640x480.

SLUS-20001 executable CRC E84C9242 now has its own progressive profile,
in addition to the later USA CRC 67454C1E. This does not enable its FPS
or native optimization patches: those remain restricted to the later USA
executable. Existing regional widescreen, memory and I/O profiles compose
independently.

All 111 file-backed display fingerprints map to the earlier executable.
Their original values match the later build except the VS-screen helper
call at 003C3F64 (original 0C0F361E). Code addresses shift by differing
amounts; data templates shift by 0x100. This is not a uniform-offset port.
The new tables retarget helper jumps/calls and relative branches, retain
the common GP-relative replay field, and keep the existing low code-cave
ownership. Resume upgrades have their own mapped immutable-code table.
The actual CRT mode site is 003988CC, not the later build's 00398954.

The boot verifier selects the exact ELF CRC and validates all 111 original
words before allocating eight-MiB GS backing. Filename/region validation,
external-ELF rejection and renderer gates remain in place. Stock/OFF retain
the original four-MiB interlaced setup and receive no display writes.

Cable selects SetGsCrt 0x50, INT=0, DX=312, DY=35. VESA selects 0x1A,
INT=0, DX=276, DY=34. Both measured DISPLAY envelopes have MAGH=1,
DW=1279, DH=479, corresponding to full 640x480 output. The verified plan
uses 60000-mHz emulated cadence. This is actual game/GS setup, rather than
only turning frontend deinterlacing off.

Main colour remains PSMCT24. AUTO keeps PSMZ16S; MAX uses PSMZ24;
MAX FX also expands shadows to 512x512 PSMCT16S at retired page 210.
Its target at 0046B0A0 and TEX0 constructor at 00356BE0 agree on page 210
(TBP=6720). Live fight checks on both renderers observe the 512-square
shadow target and coherent texture descriptor; main GS contexts show
FRAME=010A0000 (PSMCT24, 640-wide) and ZBUF=31000200 (PSMZ24).

Validation covers twelve cold output/quality cases on Vulkan and paraLLEl-GS,
matching state restore on both renderers, cross-output and cross-executable
rejection preserving all 32 MiB of EE RAM, pre-entry save/restore, initialized
fight restore, and TOOL mode with the existing EE cache and retail heap.
A scripted playthrough reaches a fight; the timer advances normally.
The unit suite fails against the exact preceding manager and passes with
this implementation in C89, ASan/UBSan and MinGW/Wine. Touched interfaces
also compile in MinGW and Apple shapes.

No renderer/shader sources, payload copies or staging paths change. Static
tables remain owned for the core lifetime; recurring writes skip unchanged
words. This port makes no performance, exhaustive ending-replay or long-run
audio/FMVs synchronization claim. Japanese/Korean display profiles, regional
FPS/native ports and PS3-style HUD/menu proportions remain unfinished.
