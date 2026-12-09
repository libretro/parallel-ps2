# System HLE Emulation

`System > HLE Emulation` (`pcsx2_hle_emulation`) is an experimental,
restart-only option, default Off. It applies to every game with either system
memory layout. It is independent of Patch Manager and expansion-RAM patches.

On enables supported host implementations at IOP IRX import calls. Unsupported
modules, exports, versions, implementations and unsafe individual calls execute
their original LLE code. A module can mix HLE and LLE functions. Existing `host:`
filesystem services are independent of this option.

## Supported implementations

The first adapter handles SYSCLIB `memcpy` (export 12) and `memset` (export 14)
for import ABI version 1.1 (`0x0101`) and the verified wrapper/helper instruction
fingerprints in `IopBios.c`. An import's version describes its ABI requirement;
it does not by itself identify the implementation the loader resolved. Both
checks are required. No game serial, CRC or fixed module address is used.

The adapter preserves caller-clobbered registers, the return value, the wrapper's
saved-RA stack write, and the original guest instruction count. Host work can
be reduced without making the emulated IOP run faster relative to the EE.
Interpreter/ARM64 fallback calls account for the import delay slot. The x86
JIT provisionally accounts for its block prefix and restores that charge if the
adapter declines the call.

Only 16..16384-byte calls in contiguous exposed IOP RAM are considered. Calls
that could cross the next IOP event or EE timeslice remain LLE. So do overlapping
copies, hardware accesses, RAM-mirror crossings, cache-isolated writes, PS1 clock
mode, pending hardware interrupts, and writes aliasing the active routine,
import identity or saved-RA slot. The fallback runs the original instructions;
it does not substitute a generic C library call with different corner cases.

Versions and executable bytes are rechecked on every call, including after
module replacement, reset or savestate load. Eight fixed cache entries retain
verified instruction bytes, allowing subsequent checks to use byte comparisons.
Eviction repeats verification. This host-only cache is not emulated state and
does not allocate during gameplay.

The required guest copy writes directly into destination RAM. The small code
snapshots remain because they detect changed guest code without hashing it on
every call. No intermediate payload buffer or extra guest-memory copy is added.
JIT invalidation covers both destination writes and the saved-RA stack store.

### INTRMAN context query

`QueryIntrContext` (export 23) also has an adapter for import ABI 1.2 and one
verified implementation. This is a read-only stack-range query, not an HLE
replacement for interrupt dispatch. The adapter recomputes the result from the
current raw guest SP every time. It preserves the exact strict boundaries,
clobbered `a0`/`v1`, and the eight- or ten-instruction path and return delay slot.
Unknown implementations and calls crossing an event/timeslice remain LLE.

Thirty-two fixed verification entries retain the 40-byte routine and up to 256
bytes from its import header through the calling stub. Every hit compares both
snapshots. Checking the entire import span detects a nearer replacement header
as well as changed names, versions, ordinals and resolved jump targets. This
avoids repeating the backward header scan on a hot call. Longer import spans
use uncached verification; eviction only repeats verification. These copies
prove that code and module identity are unchanged; they never cache the answer
or add a guest payload copy. No new savestate block or gameplay allocation is
needed.

A diagnostic 3,600-run trace contained approximately 435,000 context queries.
That identifies a useful investigation target, not a frame-time improvement.
Interrupt suspend/resume, hardware accesses and dispatch still execute LLE.

Export names and import ABI versions are documented in the
[PS2SDK INTRMAN header](https://israpps.github.io/ps2sdk/intrman_8h.html).
Executable matching and cycle counts come from the verified guest instructions.

## Extending support

Add each supported ABI/version and implementation deliberately, with a matching
adapter and differential LLE fixture. Do not equate a module name or compatible
import version with identical register effects, timing or executable code.
Different implementations can share an adapter only after those checks pass.

PADMAN/MCPADMAN, MCMAN and their threads, RPC protocols and device state still run
LLE. This change does not bypass their loading or free their IOP allocations.
Replacing those modules needs version-specific initialization, shutdown, RPC,
interrupt, device and savestate behavior; their memory helpers alone do not
implement those protocols.

## Validation

Run `sh tests/iophle/build.sh`. The suite compares CPU state and RAM against the
real IOP interpreter, checks the x86 handler's cycle-accounting contract, and
exercises unknown versions, changed/replaced code and import headers, event and
memory guards, metadata, Off behavior, and upper TOOL IOP RAM. It reuses the
surrounding-machine stubs from `tests/iopcore`; it needs no disc or BIOS image.

A successful software-renderer game trace is a compatibility check for that
trace, not a claim that every game or module revision is supported. Whole-core
performance must be measured independently of picture/audio hashing. Keep the
option Off when it does not help a workload.
