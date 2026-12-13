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

**Fast I/O = Auto** follows **Fast CD/DVD Access**. The ordinary supported path
raises large file reads from **128 sectors / 256 KiB** to **144 sectors /
288 KiB**, within the original driver buffer geometry.

On recognized later driver layouts, TOOL memory plus an active EE cache can
also authorize **256-sector / 512 KiB file buffers**. The loader requests a
larger allocation from native IOP SYSMEM. The allocation grows by **1 MiB**,
providing **two dedicated 512 KiB banks**. Module, kernel, loader and allocated
extents must all match before those banks are redirected. An apparently unused
upper IOP address is not treated as an allocation.

Selecting TOOL alone does not guarantee the 512 KiB path. BIOS/kernel
compatibility and allocation success matter. An unsupported expanded layout
retains the ordinary supported path. Japanese v1.20/v2.00 and Korea use their
independently verified **288 KiB** paths and original allocations; they do not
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

Support for one feature does not imply every enhancement or tier. Unknown code,
archive tables, modules or ownership decline the corresponding enhanced path.

## Configuration and states

For the EE cache, select TOOL and Expansion RAM Enhancements Auto. For enlarged
file-read limits, also select Fast I/O Auto and Fast CD/DVD Access. For enhanced
progressive output and GS backing, select Display Enhancements AUTO/MAX/MAX FX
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
