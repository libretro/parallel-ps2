# Tekken Tag Tournament: Fast I/O

Patch Manager offers `Auto` (default) and `OFF`. `Auto` requires the active
Fast CD/DVD Access setting. Restart content after changing either setting.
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
There is no new allocation, payload copy, buffer layout or audio latency.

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
read/sector delays to five percent, retaining its long-seek exceptions. Fast
I/O complements that behavior; it does not invent a new drive-speed multiplier
or change the gameplay vertical-blank wait.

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
or this exact patched cap is accepted before mutation. Unknown code stays LLE.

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

There is no proven free allocation in the expanded IOP heap for still larger
banks: the kernel may allocate that memory. Nor is it safe to prefetch through
a backend that still lends its pending sector buffer to DMA. Larger guest
banks or cache read-ahead need separate ownership and pending-transfer proofs;
this patch keeps the verified bank bound instead of assuming unused memory.

## Validation

`sh tests/tttfastio/build.sh` checks metadata, policy, relocation carry cases,
import identity, ordered/bounded profile metadata, original/patched cap
recognition and module-list ownership (including two linked instances and a
stale unlinked copy). The accompanying report records real-disc request and
payload comparisons, System Memory/cache/fast-drive combinations, state
restoration and build checks. The independent [loader format investigation](https://github.com/adanft/TekkenTagDecomp/blob/main/docs/systems/files.md)
provides background; no code from that project is incorporated here.
