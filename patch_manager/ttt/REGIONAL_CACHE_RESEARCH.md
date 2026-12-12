# Regional EE sector-cache verification

## Supported identities and ownership

The six later executables have the same 748-record, 16-byte EE file-table
format. Each immutable profile records its actual table address, full
table hash, SDK entry, BSS-derived retail heap allowance and unique
GetMemorySize wrapper. Selection requires the exact serial/executable CRC.
Early Japanese v1.20/v2.00 use separately guarded 12-byte tables and actual
loader ownership, described below.

| CRC | File table | Full table word hash | Retail heap bytes | GetMemorySize |
| --- | --- | --- | --- | --- |
| `67454C1E` | `0x00509E40` | `0xBBF7CAC259351BE9` | `0x00032110` | `0x00400640` |
| `E84C9242` | `0x00509D40` | `0xFE872F03F7CAE229` | `0x00032210` | `0x00400580` |
| `0DD8941C` | `0x0050E1C0` | `0x4087FBD086D91DF7` | `0x0002E210` | `0x004017C0` |
| `D07E8F35` | `0x0050E1C0` | `0x4087FBD086D91DF7` | `0x0002E210` | `0x004017C0` |
| `06979F19` | `0x004F9F10` | `0x490D3A3253086547` | `0x0010E450` | `0x003FEF00` |
| `D73A8856` | `0x00506640` | `0xBBF7CAC259351BE9` | `0x00035618` | `0x00404A80` |

Auto still requires active 128-MiB EE / 8-MiB IOP memory. The complete table
is bounded and hashed before any filter mutation. Only records identifying
EE-loaded files enter the filter; stream/filler records retain the normal
drive path. Physical archive placement comes from the ISO filesystem.

The guarded startup helper validates the SDK sequence and original syscall
wrapper before bounding the EE heap to retail capacity and reporting 32 MiB
through that wrapper. The retail stack remains independently bounded.
Unknown/partial code authorizes no writes. At a failed startup proof the
cache and enlarged-I/O authorization are disabled. This does not enable
regional FPS, Display Enhancements or native-code patches.

## DVD payloads

The Korean image uses DVD reads. The old cache explicitly accepted only
2048-byte CD controller blocks, so a valid Korean table alone produced no
cached requests. DVD blocks contain a 2048-byte drive payload within a
2064-byte packet. The cache now accepts both forms in 2048-byte read mode.
It stores the payload before decryption. The existing controller still
builds the sector/layer header and EDC bytes and performs decryption and
DMA bookkeeping on each read. Raw CD/audio modes remain excluded.

Synthetic checks compare cached and uncached 2064-byte DMA results over
single-layer, PTP/OTP and layer-boundary cases with every supported
XOR/rotation setting: 192 configurations, 384 controller executions,
including packet canaries, unchanged cached payloads, IRQs and code clears.
The request's mode must also match before a cache hit can be returned.

## Savestates

Cache tags, filter and payload retain their existing guest-owned layout.
Restoring an enhanced state verifies the selected table identity and adopts
the existing storage without clearing it or reopening the archive. CPU
identity is checked before RAM restoration. An uncached game autoload may
not silently activate Auto over its saved live heap. Both incompatible
ownership directions are rejected and rolled back; an unchanged running
fallback session may retain its own uncached snapshot.

Twelve local cold/autoload checks cover all six identities. The five CD
builds recorded actual hits and misses; their tags/filter/counters survived
fresh-process autoload exactly. The DVD follow-up recorded 3904 eligible
sectors and preserved its populated snapshot on autoload. No natural DVD
repeat-hit was observed in that short gameplay segment; hit packet behavior
is verified by the synthetic controller comparisons. These are compatibility
checks, not a measured loading-speed claim or full playthrough.

Three additional runtime tests reject an uncached game state in an Auto
BIOS session, an uncached state in an already cached game session, and a
cached state in an Off session. The full 128-MiB EE RAM hash is unchanged
after each rejection. Existing mode tags and memory-size requirements stay.

## Validation and copies

The Linux core builds. Twelve relevant unit configurations, including
ASan/UBSan, pass; touched C units compile in MinGW and Apple macro shapes.
The savestate TSan lane uses process-local ASLR control for the older host
runtime. No renderer source or shader changes are involved.

No allocation or extra payload staging is introduced. Table hashes borrow
the existing immutable RAM and are checked at setup/ownership restoration.
The existing 2048-byte cache snapshot is required because the IOP reuses
its DMA destination. DVD headers remain generated directly in that final
IOP destination; no 2064-byte packet copy is cached or retained. The cache
read path keeps the established bounded guest storage and tag lookup.

## Early Japanese request-owned admission

JP1.20 CRC 40DA9BB8 has its 748-record, 12-byte archive table at 5B8000
(word-FNV 34DB1385AFE5C237). JP2.00 CRC 844B58EE uses 5B84B0
(6DD5C3E6112EFB77). The packed third word contains a record ID and sector
count for every file, including voice/IOP data. It is not the later table's
EE-ownership column; copying later IDs would misclassify reordered voices.

The guarded loader entries 4556A8/455A68 provide the missing distinction.
With a3=0 they normalize the destination to the EE uncached alias and the
worker issues RPC 204E. With a3 nonzero the direct destination is retained
and RPC 2045 selects the other/IOP transfer. The owned RSPU2DRV dispatcher
confirms 204E queues type 2 and its EE SIF-DMA path, while 2045 queues type 3
and its separate local/SPU transfer path. Streaming uses other commands.

Auto starts with an empty filter. Before the loader queues an actual EE
request, a guarded native callback marks only that file's physical sectors.
The original entry's 96-byte stack adjustment executes exactly once and all
other CPU/FPU state is preserved. Cold Off installs no EE hook or recurring
patch; a live disable restores a hook installed by this instance. Declined
admissions retain original drive behavior. The callback validates 19 loader
words, the complete table hash, file/destination bounds and a guest-owned
16-byte archive-placement header. No payload is copied by this hook.

The header at TTT_XRAM_STATS+16 contains magic 45454A54, executable CRC,
archive LBA and archive sector count. Tags, learned filter, payload and header
survive in the existing guest-owned RAM/state. Fresh-process restore checks
the header as well as table identity, without reopening the archive or
clearing populated storage. EE/IOP/controller accesses stay on the VM's CPU
owner; configuration happens while it is parked. There is no new allocation,
lock or pipeline creation. Required immutable sector snapshots remain.

The verified retail heap limits are 748D0/743D0 at entry 416F58, with unique
GetMemorySize wrappers 4BD720/4BDBE0. Guest heap and reported RAM retain retail
bounds while cache storage occupies the existing expanded-RAM reservation.
Auto still requires 128 MiB EE/8MiB IOP memory and matching saved ownership.
Both early cold boots populated 5740 slots, marked 9067 sectors and avoided 151
backend requests in the short selection sequence. Fresh-process compatible
loads preserved metadata/tags exactly and admitted additional stage sectors (4304 for JP1.20 and 4796 for JP2.00 in
the composed Code Optimizations run).
Off and corrupt-header states were rejected with all 128 MiB EE RAM unchanged.
These are compatibility/caching proofs, not a full-game loading-speed claim.
