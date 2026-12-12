# Regional Fast I/O verification

## Verified shared driver layout

USA v1.00/v2.00, Europe v1.00/v2.00 and Japan v3.00 contain byte-identical
RSPU2DRV `.text`, relocation tables and buffer geometry. Their `.rodata`
build strings differ. Reusing the USA full hash would reject the other
four drivers, while ignoring `.rodata` would weaken the existing identity.
Each build therefore retains a distinct complete normalized-code hash and
raw input-image hash. Selection requires its exact serial and executable
CRC. The known module-owner, ABI/import, relocation, allocation and heap
checks remain intact.

| Executable CRC | Normalized code hash | Raw IRX SHA-256 |
| --- | --- | --- |
| `67454C1E` | `0xfc3b59f784f293a9` | `ea6baae30a0a8bef4aed1817e68a2dfc6275b6203057e56ca34bcc5930792cf1` |
| `E84C9242` | `0x43523ec4e2f8a7ba` | `9ade6317e5619f73de139a697768109b2f3733865de87233ebc6a36374ddc378` |
| `0DD8941C` | `0x6b40be5a8f7813a9` | `014f82112667bd64aa994a55f1c481f89b7c4fcbc24a8a241f4aa28a475d5616` |
| `D07E8F35` | `0xd5fa0422c0f074ee` | `cb375778b8354f3823daf00da6375b495c06998c36e8f4604364f2c190fa26ed` |
| `06979F19` | `0x1d1d5f00c91af2a9` | `8596700aefefa9bba5b68ec6b959f20edd395ad50a99f8556bb576aa5079fb8d` |

The normalized span is 0xA090 bytes, including text and read-only data.
The read limit words remain at relative offsets 0x2104 and 0x2110; module
text/data/BSS sizes are 0x9AF0/0xD00/0x112484. These offsets are relative
to the kernel-owned module, never a scan result in unused IOP memory.

Auto still follows Fast CD/DVD Access. Ordinary supported file requests
use 144 sectors (288 KiB) instead of 128 (256 KiB). OFF restores the old
limit after loading an enhanced state. Stream/audio buffering is unchanged.
The existing 256-sector/512-KiB path still requires TOOL memory, an active
EE expansion cache, the original strict kernel/loader profile and a native
SYSMEM allocation whose owned extents prove the wider banks fit. Selecting
a regional driver does not authorize an expanded allocation on its own.

## Other layouts

Japan v1.20/v2.00 have text sizes 0xBB80/0xBB90 and use a distinct
read-limit ABI, documented below. Korea has its independently verified layout described below. The early
Japanese builds still require distinct semantic and relocation profiles, so
Fast I/O remains disabled for those two executables.

Other regional FPS, Display Enhancements, expansion-cache and native
optimization profiles are not enabled by this change. Feature visibility
is independent: a verified regional Fast I/O driver does not imply the
USA game-loop patches can be applied.

## Validation and costs

Five regional cold boots read back the installed 144-sector limits. Five
fresh-process loads of those enhanced states with OFF read back both
original 128-sector instructions. Synthetic tests cover exact serial/CRC
policy, independent hashes, wrong/zero expected hashes, relocation/import
normalization, partial patches, module ownership, heap ownership, expanded
geometry and state restoration. ASan/UBSan, IOP glue, state extension,
existing expansion-cache, Patch Manager and widescreen suites pass.

The Linux core builds; touched C units also compile in MinGW and Apple
macro configurations. The existing USA TOOL/512-KiB path is checked as a
runtime regression against the exact parent: SCPH-39001 enables 512 KiB,
while SCPH-10000 retains the 288-KiB fallback with both builds. These are
compatibility checks, not a speed claim or
a complete regional playthrough.

No payload copy or allocation is added. Code borrows the existing immutable
relocation profile and compares against the selected identity; no profile
copy is made. The existing sector snapshot remains necessary because the
IOP reuses its DMA destination. The existing raw-image hash remains part
of allocation authorization, with the correct per-build expected value.

## Korean DVD driver

SCPS-56002 CRC D73A8856 selects an independent driver profile. The exact raw
RSPU2DRV SHA-256 is abeef0724a6ce1dc031d72e1cbf618a612eefe3cc54bcaf5ddb36603d447355e.
The normalized span is A070, with text/data/BSS sizes 9AE0/CF0/112484 and
complete module size 11CC54. Its read-limit instructions are 20F4/2100, and
its file/stream mode byte is 11B5E2. Registration and state restoration require
the strict kernel-owned module chain with these dimensions and exact normalized
relocation/import hash. Partial cap pairs and corrupt code decline.

Auto uses 144 sectors (288 KiB) in the existing buffer geometry, whose banks
already have the 48000-byte stride needed by that limit. OFF restores 128
sectors after loading an enhanced state. The Korean driver does not reuse the
USA 512-KiB loader/allocation proof. Its original buffer allocation and stream
path remain unchanged. The mode/CRC selection borrows constant profile tables;
no extra payload or profile copy, runtime allocation or synchronization is added.
The existing sector snapshots remain required because the IOP reuses DMA memory.

The profile generator requires the exact IRX SHA and reconstructs every HI/LO,
J26, R32, import and stub table. The same derivation was independently checked
against the existing USA profile, reproducing all tables and its hash exactly.
Synthetic policy/offset/partial-pair/corruption tests and ASan/UBSan pass. The
private Linux core builds and touched IOP/Patch Manager units compile in MinGW
and Apple shapes. A cold Korean DVD boot reads both 144-sector instructions
from its owned module; a fresh-process load of that enhanced state with OFF
reads both original 128-sector instructions. These checks do not claim a
physical-drive speedup or a complete Korean playthrough.


## Early Japanese 1.20 and 2.00

These unoptimized drivers have independent full relocation/import profiles.
The ordinary file-read clamp is at 3964/3970 for version 1.20 and
3974/3980 for version 2.00. Its canonical instructions use v1/v0
(28430081 / 24020080), unlike the later driver's v0/s0 pair. Changing
only the two immediate bounds selects 144 sectors instead of 128, within
the original buffers with 0x48000-byte stride. No bank, payload,
stream/audio setting, RPC protocol or allocation is changed.

The full normalized text/rodata hashes and exact raw IRX SHA-256 identities
are separate for both revisions. The independent generator rebuilds every
relocation pair, import ordinal and resolved-stub normalization from the
exact supported image. Partial or foreign patches reject mutation.

Kernel module ownership checks require text sizes BB80/BB90, initialized
data D90 and BSS 1124B4. Registration uses callback 1EC rather than D0;
subtracting the later callback offset would identify the wrong module.
The existing owned-chain bounds and cycle checks remain. Mode bytes
11D752 / 11D762 guard ordinary file reads. The neighboring stream-state
halfwords have different semantics and are not used as mode gates.

The older layouts retain their original allocation; the later USA
512-KiB proof is not reused. Auto follows Fast CD/DVD Access, while OFF
restores both original clamp instructions after a compatible state load.
This component does not enable early Japanese FPS, Display Enhancements,
expansion cache or Code Optimizations.
