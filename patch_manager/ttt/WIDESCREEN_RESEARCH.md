# Tekken Tag Tournament widescreen research

## Scope and evidence

The boot executables were extracted from the user's local retail disc images.
CRC is the core's XOR-of-32-bit-words executable identifier; SHA-256 below
distinguishes the actual files. Duplicate images of the same executable do
not constitute another supported revision. Every listed projection site is
a unique match of the same `sceVu0ViewScreenMatrix` instruction sequence.

| Build CRC | Boot executable | First scheduling slot | Executable SHA-256 |
| --- | --- | --- | --- |
| `0DD8941C` | `SCES_500.01` | `0x34b014` | `71f3ff92a50fdbf3d7fb7077f5043f99d38c57e58d35b4ee411a4892aab7b1c1` |
| `D07E8F35` | `SCES_500.01` | `0x34b014` | `a5421067750177f19ba9c42723c89d278ac849b02a6f14a791b621e94a20db07` |
| `40DA9BB8` | `SLPS_200.15` | `0x40af4c` | `e9a8aa6c48b49296144aeffce6d2134e5fb007374b1c5d809687b038b048306a` |
| `844B58EE` | `SLPS_200.15` | `0x40af4c` | `25669e12153f139fa4335df949335a4eb98c38e1b0dbd9f381687298f5f01627` |
| `06979F19` | `SLPS_200.15` | `0x34b004` | `3c73ff349a03181696b946e901c86d40038adadb66df8f8fb03965883e1c091d` |
| `D73A8856` | `SCPS_560.02` | `0x34b56c` | `1a22641fb8eeb603b3015dbe4eee77898e3f0476f54581cf7fcdd09610747ed8` |
| `E84C9242` | `SLUS_200.01` | `0x34afbc` | `3427d5a224a19f00786b3aac0e40d2f7d8b5cc22b400e0fbf1a321662072beda` |
| `67454C1E` | `SLUS_200.01` | `0x34b014` | `8057ac6ffcdbe86f1956804797be85fca808811bf9ceb5e9e8dac1e4b05f889a` |

## Legacy database audit

The serial-only USA entry used `0x34B014`, which is correct for v2.00 but
overwrites real instructions in v1.00. The latter's scheduling slots are
at `0x34AFBC`. The extra extended type-9 line in that database entry was
not a CRC guard: this core's extended-patch interpreter ignores type 9.

Both European revisions share the database's projection address. Japan
v1.20 was patched; Japan v2.00 was not, despite the unconditional success
message. Japan v3.00 used `0x3F4E0000` (0.8046875), rather than 0.75.
There was no Korean entry. Every nonzero aspect hint selected a fixed
16:9 factor, including 16:10, 21:9 and 32:9. No entry corrected 2D layout.

## Replacement

Patch Manager offers OFF, Auto, 16:9, 16:10, 32:9 and 21:9, in that order.
Auto is the default and follows the aspect selected by the global widescreen
hint. A disabled hint, unimplemented build or unsupported aspect leaves the
game at stock 4:3. Content restart applies the selection. It scales
the horizontal camera projection by `(4/3)/target_aspect`, retaining the
vertical projection. The full single-precision factors are respectively
`3F400000`, `3F555555`, `3F124925` and `3EC00000`.

Three original NOP slots become `LUI at,0x10`, `LWC1 f0,-8576(at)` and
`MUL.S f24,f24,f0`. The factor is at `0xFDE80`, after the display replay
guard and before the native optimization code at `0xFE000`. The original
DIV.S in the gap between load and multiply remains intact. No framebuffer,
GS register, renderer, game-loop rate, or vertical geometry is changed.

The CPU patch owner checks the exact CRC, six immutable surrounding words
and a coherent group of original, legacy or current hook instructions
before writing anything. OFF restores all three original NOPs. Legacy
Japanese v3.00 states are recognized. USA v1.00's misplaced legacy writes
are restored only when their complete pattern and surrounding instructions
match its executable. All changed instructions invalidate EE compiled code.
The paused state-load owner also reapplies or restores the hook before
guest execution. No allocation, search, or code generation occurs per frame.

Widescreen support is independent of the USA-only profiles for FPS Unlock,
Display Enhancements, expansion caching and native game-loop patches.
Recognizing one of these projection sites must not activate those patches
on another build. Their regional ports require separate verification.

## Limits

This changes 3D projection. HUD, menus and prerendered movies retain their
original layout and stretch with the output aspect. It does not add a HUD
or FMV correction. Mathematical Hor+ projection does not prove that every
stage's separate culling, scenery and effect bounds cover 32:9; that needs
broader gameplay coverage. Booting an executable is not a full playthrough.
The patch is independent of scan mode: widescreen itself neither enables
progressive output nor changes field/frame rendering.

## Validation

`tests/tttwidescreen/build.sh` uses independent retail instruction fixtures
for all eight executables, executes the emitted projection instructions
for all four aspects, checks untouched registers and DIV slots, exact OFF
restoration, coherent legacy imports, USA v1.00 damage recovery, bounds,
idempotence and all-or-nothing rejection of modified code. It runs with
ASan/UBSan on Linux and as a static MinGW executable under Wine. The real
pnach parser test verifies callback ordering after ordinary patch writes
and callback detachment. Existing Patch Manager tests remain unchanged.

Local runtime checks booted all eight discs with 21:9 and read back the
installed instructions and full factor. USA enhanced-state checks combine
the patch with 60/90/120 FPS, native optimizations, Display AUTO and both
Vulkan and paraLLEl-GS. These are smoke checks, not exhaustive gameplay or
an audio/video timing certification. Touched C units are also compiled in
MinGW and Apple macro configurations in addition to the complete Linux core.
