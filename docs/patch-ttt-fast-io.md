# Tekken Tag Tournament: Fast I/O

Patch Manager offers `Auto` (default) and `OFF`. `Auto` works with Fast CD/DVD
Access enabled or disabled. Restart content after changing these boot options.
SLUS-20001, executable CRC `67454C1E`, is supported in both System Memory
configurations, with Expansion RAM Enhancements either Auto or Off. It does
not require System HLE Emulation.

## Larger blocks inside the existing buffers

The verified USA RSPU2DRV 1.1 driver splits large file reads at 128 sectors
(256 KiB). It already reads small files of at most 256 sectors in one request.
The large-file path alternates two banks separated by `0x48000` bytes. Fast I/O
raises only the large-file limit to 144 sectors (288 KiB), exactly one bank.
The bank addresses, alternating-bank logic, read count/byte bookkeeping, error
handling, SIF/SPU2 DMA completion checks, stream thread and audio rings stay.
The verified initializer uses the 2048-byte file datapattern; registration and
state restoration retain the original cap for an unsupported raw datapattern.
This base tier adds no allocation, payload copy, buffer layout or audio latency.

Two module-relative words change:

| Offset | Original | Fast I/O |
| --- | --- | --- |
| `2104` | `2A020081` (SLTI below129) | `2A020091` (below145) |
| `2110` | `24100080` (limit128) | `24100090` (limit144) |

The complete tested route reached its ready marker one frame later with the
patch; the measured match-loading phases themselves had equal durations.
Smaller 136- and 140-sector limits did not improve that result. No end-to-end
loading-time or fight-FPS gain is established for this sequence.

A 7,675,860-byte EE-loaded file was observed through the real driver and SIF
path: 30 transfers became 27, while all 3748 sectors and every payload byte
matched both the unpatched path and original disc. This demonstrates reduced
command overhead, not a fixed percentage improvement in total loading time.

The existing Fast CD/DVD Access option already shortens ordinary scheduled
read/sector delays to five percent, retaining its long-seek exceptions. This
setting does not control Fast I/O eligibility or block sizes. Fast I/O also
shortens verified Theater ending reads on its own schedule. Fast CD/DVD
Access does not scale those reads. See the [Theater tests](../patch_manager/ttt/README.MD#fast-io-timing-for-theater-ending-reads).

## Implementation and ownership proof

An observer at SIFCMD sceSifRegisterRpc identifies the game's RPC ID 80000601
and candidate callback. It returns zero so the real LLE registration still
executes, preserving its registers, timing and protocol. The observer is not
installed when Fast I/O is inactive. It works with global HLE disabled.

Before any write, the core requires the recognized kernel ModuleInfo layout:
the chain at 0x800 must have the verified System_Memory_Manager 1.1 head and
text address0x830. The complete bounded list is validated before selecting
linked ZsRspu2Driver 1.1 instances with the expected text/data/BSS extents.
Unknown heads, malformed/cyclic lists and unlinked copies in free RAM authorize
no writes. The layout condition follows the [SDK ModuleInfo documentation](https://ps2dev.github.io/ps2sdk/loadcore_8h.html);
0x800 is a checked compatibility condition, not a universal kernel assumption.

A fingerprint covers the complete immutable text and rodata through 0xA090.
It reverses J26, paired signed HI16/LO16 (including carry), and R32 relocations.
For import tables, only loader-owned link pointers, upper loader flags and
resolved J targets are canonicalized. Module names, low ABI versions, ordinal
delay slots and terminators remain checked. The profile stores relocation
offsets and a fingerprint, not guest executable bytes. Only the original cap
or an exact supported patched cap is accepted before mutation. Unknown code stays LLE.

State loads re-derive game identity first, then inspect only linked owned
module instances and reapply or restore the cap. Buffer addresses and layout
are identical across settings; pending transfers retain their recorded size
and completion path. For example, an already-queued 144-sector transfer remains
144 sectors when an OFF session restores that state; only later cap decisions
use 128. An already-correct cap requires no code fingerprint or
write, avoiding that work for ordinary same-instance runahead. Changed words
invalidate the corresponding IOP JIT blocks.

## Expansion RAM interaction

The base patch works in retail 32MB + 2MB IOP mode. In TOOL mode it works with
the existing 64MiB EE sector cache either enabled or disabled. On cache hits,
the cache can eliminate backend reads/seeks while the larger cap reduces
remaining driver command overhead. Cold misses still follow the drive.

With Fast I/O Auto, actual 128MB EE + 8MB IOP memory and Expansion RAM
Enhancements active, a separately
verified tier can use two dedicated 512 KiB file banks and 256-sector chunks.
It first recognizes the exact SYS1.1 and MODLOAD1.1 implementations/layout
captured from the supported USA boot. Other kernels retain the base tier.

At the verified MODLOAD relocatable-image AllocSysMemory call, the core checks
the complete borrowed RSPU2DRV input IRX, parsed FileInfo, import identity,
loader code and the complete bounded SYSMEM descriptor chain. The staging
image must itself have an allocated native block, and enough free memory must
exist for the larger module block. Only this call's size argument increases
by 1 MiB. FileInfo, the input IRX and ModuleInfo text/data/BSS sizes stay intact.
The real native allocator still runs: a timed adapter handles only the import
J/LI control-flow edge. It never calls a guest interpreter reentrantly.

The native allocation grows from 0x11CD00 to 0x21CD00 bytes. The two appended
banks begin at the allocated module header +0x11CD00 and +0x19CD00. Before
changing geometry, the core proves that exact allocated extent and the full
existing driver fingerprint. Geometry changes are restricted to its original
registration call before any file count/remaining bytes exist. Three file-bank
base pairs (0x2140/44, 0x2228/2C, 0x2290/94) and three bank-stride groups
(0x2134/38/3C, 0x221C/20/24, 0x2284/88/8C) move file reads, EE SIF payloads and
SPU uploads together. The original movie area, packet header at 0x11B160,
audio rings, completion tests and alternating-bank logic are preserved.
No host payload buffer or copy is introduced.

Allocation failure gets only one enlargement attempt. The verified game
caller retries the original IRX allocation; that retry receives its original
size and the base 144 tier. Unknown profiles, insufficient memory and unsafe
handoff contexts also retain the base path. The attempt bit is serialized in
the version 2 state extension; version 1 states remain readable. An actual IOP
reset clears it. The native allocator retains ownership of the complete module block.

An expanded state retains its allocated banks/geometry when Fast I/O is OFF.
Only future caps return to 128 sectors; an already-queued 256-sector read/DMA
keeps its count and buffers. Loading an original-geometry state does not
upgrade it during an in-flight operation. Exact geometry and allocation proof
precede every write; immutable fingerprinting canonicalizes only those proven
bank words. Existing TOOL/cache allocation tags still reject incompatible
memory/cache state configurations. An early autoload also verifies the live
content and restored game identity before enabling an existing TTTXRAM cache;
its payload, tags and counters are restored in place without clearing them.

In one deterministic normal-input route, the expanded tier reduced the
7,675,860-byte file from 27 to 15 transfers with identical disc payload bytes.
Its boot loading phase stayed 91 frames. The measured match-loading phase
changed from 396 to 391 frames, and the complete ready marker from 1243 to 1238
(about 83ms earlier at 60Hz). This is a small sequence-specific result, not a
large or universal loading-time improvement or a fight-FPS claim.

## Validation

`sh tests/tttfastio/build.sh` checks metadata, policy, relocation carry cases,
import identity, ordered/bounded profile metadata, original/patched cap
recognition and module-list ownership (including two linked instances and a
stale unlinked copy), plus heap extent/descriptor safety, expanded pointer/stride
identity and fingerprint canonicalization. `tests/stateext` covers attempt-bit
replay, version 1 compatibility and malformed state extensions. The accompanying report records real-disc request and
payload comparisons, System Memory/cache/fast-drive combinations, state
restoration and build checks. The independent [loader format investigation](https://github.com/adanft/TekkenTagDecomp/blob/main/docs/systems/files.md)
provides background; no code from that project is incorporated here.
