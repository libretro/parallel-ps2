# Regional TOOL stack compatibility

## Behavior

All eight verified boot executables use the same SDK SetupThread ABI.
Their original stack argument is -1, asking the BIOS to choose a stack
using available memory. TOOL mode exposes 128 MiB of EE memory. Retain the
retail initial stack domain by supplying the explicit base `0x01F00000`
with the game's unchanged 1-MiB stack size. This is the stack base argument,
not a forced live SP of `0x01F00000`. The BIOS still creates the thread and
returns its stack pointer normally.

The two instructions at entry+0x30 and entry+0x44 become `3C0501F0` and
`24A50000`. Original retail boots and unsupported executables are untouched.
This extends the existing USA v2.00 TOOL compatibility to the other seven
verified executables. It does not enable their FPS/display/EE-cache patches.

| CRC | Entry point |
| --- | --- |
| `0DD8941C` | `0x003572A0` |
| `D07E8F35` | `0x003572A0` |
| `40DA9BB8` | `0x00416F58` |
| `844B58EE` | `0x00416F58` |
| `06979F19` | `0x00357208` |
| `D73A8856` | `0x003578A0` |
| `E84C9242` | `0x00357248` |
| `67454C1E` | `0x003572A0` |

## Authorization and state behavior

Configuration requires the exact serial/CRC and active 128-MiB backing.
The CPU patch owner or paused state-load owner validates the complete
23-word SDK sequence before writing either instruction. A coherent heap
pair already bounded by the USA expansion cache is accepted independently;
its heap instructions are retained. Unknown or partially patched stack and
heap pairs authorize no writes. Already-correct stack instructions require
no changes. Every changed instruction unprotects the EE page and clears its
compiled code through the existing paused/CPU-owner writer.

The helper does not move a live stack, rewrite a saved SP, reserve cache
memory, change heap policy or resize RAM. System Memory remains a restart
setting. Turning TOOL off starts the original executable with retail
memory. A state retains its memory-mode compatibility requirements.

## Validation and costs

`tests/tttretailstack/build.sh` checks all eight independent SDK fixtures,
executes the two emitted argument instructions, checks the other startup
words remain unchanged, and covers off/unknown neutrality, actual backing,
missing writers, every damaged fingerprint word, partial patch rejection,
bounded-heap composition and idempotent state imports. Plain, ASan/UBSan
and MinGW/Wine runs are supported. Existing Patch Manager, state and Fast
I/O tests also pass. The existing savestate suite passes including TSan
with process-local ASLR disabled: its older TSan runtime cannot reliably
start under this host's 32-bit mmap randomization. No global setting changes.

Eight local cold boots with TOOL memory read back both patched instructions
and an observed physical EE stack pointer below 32 MiB after 1200 frames.
Display/FPS/widescreen enhancements and expansion caching were disabled in
those checks. This verifies startup compatibility, not a complete regional
playthrough or the unfinished regional enhancements.

The immutable profile storage is bounded by the eight verified builds.
There is no allocation or payload copy. The RAM borrow lasts only through
the CPU/paused-owner call. Two scalar instruction stores are needed when
the startup sequence first requires correction; an unchanged pair performs
no writes or cache invalidation. Existing sector/DMA snapshots remain intact.
