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

Thirty-two fixed verification entries retain the matched routine and up to 256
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
Interrupt dispatch remains LLE; the guarded adapters below never dispatch an IRQ.

Export names and import ABI versions are documented in the
[PS2SDK INTRMAN header](https://israpps.github.io/ps2sdk/intrman_8h.html).
Executable matching and cycle counts come from the verified guest instructions.

### INTRMAN interrupt suspend/resume

`CpuSuspendIntr` (export 17) and `CpuResumeIntr` (export 18) support verified
INTRMAN 1.2 implementations. Suspend uses the normal destructive I_CTRL read,
which clears the controller, and optionally writes the previous full value to
caller-provided RAM. It preserves the `-102` return when the old value is zero.
Resume writes the caller's full value through the normal I_CTRL hardware path.
The adapters preserve registers, RAM writes/JIT invalidation, both suspend
branches, and complete guest instruction counts. Hardware accesses occur at the
corresponding instruction points rather than being replaced with backing-word
edits. The interpreter's import delay slot is included in that accounting.

Calls with pending enabled interrupts remain LLE, including a resume that could
schedule an exception or an earlier branch. So do calls crossing an event or
timeslice, cache-isolated/PS1 accesses, and suspend output pointers outside safe
aligned RAM or overlapping the active code/import identity. Fallback performs no
I/O and leaves the caller's state untouched. Interrupt dispatch and other kernel
module functions continue to run LLE.

The shared verification cache tags entries by export and checks the full
implementation-specific routine length (up to 44 bytes). This prevents reuse
across different exports at a replaced stub. Its fixed snapshots are still
needed to detect modified code and import identities without a backward scan.
No payload buffer, lock, gameplay allocation or savestate block is introduced.

### TIMRMAN counter reads

`GetTimerCounter` (export 10) supports import ABI 1.1 and one verified
implementation. The [PS2SDK TIMRMAN header](https://ps2dev.github.io/ps2sdk/timrman_8h.html)
identifies that export; executable matching and register/cycle effects come
from the guest routine. This adapter is global under System HLE Emulation,
independent of Tekken Tag, Patch Manager and the selected System Memory size.

Only the six exact encoded counter-register IDs are handled. Counters 0-2 use
the existing 16-bit hardware read and counters 3-5 the existing 32-bit read.
The adapter preserves each backend's existing read timestamp: the interpreter
reaches the seventh instruction, while native x86 has charged its first
six-instruction branch block before the load. Both finish nine routine cycles.
The interpreter's pending import delay slot is included separately. Counter
values therefore retain each backend's existing clock behavior. It does not cache a counter
value, emulate a timer in host wall time, or replace interrupt dispatch.
Only the direct x86 HLE entry and pure interpreter execution use this adapter.
A native backend handing just its import stub to the interpreter stays LLE
until that backend's counter-read clock is independently verified.
Other IDs, unknown implementations/ABIs, pending enabled IRQs, cache isolation,
PS1 mode and event/timeslice crossings fall back without reading hardware.

The shared small-module verification cache now tags module name, ABI, export,
body size and fingerprint, and still compares executable bytes and the complete
header-to-stub span on every hit. Its fixed snapshots are identity proofs;
no guest payload copy, gameplay allocation or emulated-state field is added.
Differential tests cover every counter width, cycle-dependent read values,
interpreter/JIT accounting, changed code/import identity and safe fallback.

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
