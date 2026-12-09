# Tekken Tag Tournament: Expansion RAM Enhancements

The Patch Manager option is `Auto` (default) or `Off`, read when content
loads. `Auto` requires the active machine to have 128 MiB EE RAM and
8 MiB IOP RAM. It does not change System Memory itself. Pending frontend
option changes do not enlarge a running machine; restart content.

Only SLUS-20001, executable CRC `67454C1E`, is supported. Other pressings
stay on their ordinary read path. The USA executable inspected has SHA-1
`c7ad9a022bdc836827a0cc093f91b4281836f2bb`.

## What the extra memory does

A direct-mapped cache holds 32,768 ordinary 2048-byte data sectors in
64 MiB of expanded EE RAM. The executable's 748-entry file table at
`0x00509E40` identifies sectors belonging to files loaded into EE RAM.
The ISO filesystem supplies TEKKEN.BIN's actual starting LBA; there is no
hardcoded disc LBA. Movies, music streams, IOP-only sound data and filler
are not retained, so sequential playback cannot evict useful asset data.

A successful cold read still uses the drive and its original timing.
Its sector is snapshotted before hardware decryption and before the IOP
reuses its DMA destination. A hit borrows the saved sector directly for
the existing IOP DMA copy, bypassing the backend read and optical seek.
It retains the existing DMA, interrupt and command-completion paths;
there is no immediate success callback that could precede the DMA.
Collisions replace a slot; unsupported modes and errors use the drive.
No sector payload allocation takes place while playing.

This targets repeated fighter/stage loads, not first loads, and makes no
claim of a fixed percentage reduction in complete match-loading time.
It does not enlarge GS VRAM or SPU2 sample RAM, change simulation or
input cadence, or add a new cache/audio buffer in the extra IOP memory.
The IOP still has the full 8 MiB selected by System Memory, but this
particular enhancement uses the extra EE RAM.

## Guest memory ownership and state

Tags begin at `0x02000000`, payload at `0x02020000`, two diagnostic
counters at `0x06020000`, and the sector eligibility bitmap at
`0x06021000`. The reserved extent ends at `0x06031000`.

The executable's load segments end at `0x01FCDEF0`. Boot patches bound
InitHeap to 32 MiB (size `0x32110`) and make its GetMemorySize wrapper
report that allocation limit. InitMainThread uses the retail 31..32 MiB
main stack. The latter compatibility fix also applies with the cache
Off on a TOOL machine: the tested retail BIOS otherwise stalls while
setting up a high-memory stack. All of these writes are applied at the
ELF entry, before startup executes, as well as by the continuous patch
path. They do not overlap the FPS or renderer patches.

Original instruction words at the patched USA addresses:

| Address | Original | Cache mode |
| --- | --- | --- |
| 003572D0 | 3C050000 | 3C0501F0 |
| 003572E4 | 24A5FFFF | 24A50000 |
| 00357308 | 3C050000 | 3C050003 |
| 00357310 | 24A5FFFF | 34A52110 |
| 00400640 | 2403007F | 3C020200 |
| 00400644 | 0000000C | 00000000 |

Metadata and payload live in EE RAM, so states restore both together.
`TTTXRAM` distinguishes these states from ordinary `TOOL128` states.
Loading across these allocation layouts is rejected before live state
is modified. Load a state after the disc's supported executable has been
identified; a pre-boot session has not established cache ownership yet.
Reset and media changes invalidate the cache; a media change also
suspends hits until the supported disc is identified again.

## Feasibility findings

The supplied brainstorming text is not an executable specification.
The outer archive loader does not decompress its entries; this does not
mean every entry is uncompressed. Motion data uses a separate packed
delta/run-length bitstream decoded during gameplay at `0x00363D00`. EE-loaded
files generally have the first 2 KiB XOR-descrambled. A small custom
LZSS-style decoder at `0x00364448` is used for an image embedded in the
executable during boot. That LZSS routine is not a verified recurring archive
inflation bottleneck. See the independent
[format investigation](https://github.com/adanft/TekkenTagDecomp/blob/main/docs/systems/files.md).
No code from that project was incorporated into this implementation.

The inspected file table's EE-loadable entries total about 318 MiB;
preloading that entire set in the extra 96 MiB is impossible. A bounded
cache of the working set is feasible. Full-roster residency, rewritten
animation/geometry pipelines, larger IOP audio rings, DSP and input or
rollback buffers require separately verified engine/module changes and
are not part of this patch.

## Validation

`tests/tttxram/build.sh` exercises policy, layout, sector identity,
eviction, skipped streams/modes, invalidation, backend fallback and
cached versus uncached seek timing. `SANITIZER=address,undefined` enables
the sanitizer lane. `tests/statebound` checks the option metadata and
retains its serialization-bound tests in both System Memory modes.

A real-disc headless software-renderer run was also used for boot,
cold-path frame hashes, cache/state rewind and warmed-checkpoint replay.
See the accompanying delivery report for the measured scenario and its
limits; a warmed checkpoint is not a full match-loading benchmark.
