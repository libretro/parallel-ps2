# IOP idle entry shortcut

The x86-64 backend already fast-forwards pure idle loops through WaitLoop.
Small EE timeslices can nevertheless enter and exit native code repeatedly
while the IOP remains in such a loop. The shortcut finishes eligible timeslices
in the backend entry wrapper and avoids that native entry/frame/dispatch/exit.
It is general, uses the existing WaitLoop behavior, and is independent of
System HLE Emulation and Patch Manager. No game executable is modified.

## Eligibility and lifetime

Only an already-compiled RAM block consisting of an unconditional self-J and
an exact NOP delay slot is registered. It must have been compiled with WaitLoop,
with exactly two instructions/cycles and no special boot hook. Other blocks,
conditional branches, JALs and non-NOP delay slots retain their normal entry.

Eight fixed entries retain the raw guest PC and compiled-block identity.
A shortcut requires both to match the current lookup table. Normal code
invalidation changes that identity and forces the native path/recompilation.
Reset and shutdown clear the entries and restore the original ExecuteBlock
entry point. Distinct raw PC aliases are not interchangeable. No guest code or
payload snapshot is kept and no gameplay allocation or lock is introduced.

## Timing

The shortcut uses the same ceiling-to-IOP-cycle conversion and preserves the
negative EE-budget remainder. It can finish only when the timeslice ends by
the existing native path's rules before an event must be polled. Event crossings,
wraparound, half-range timestamps and oversized signed budgets stay native.
Equality ends the budget before polling, matching the emitted WaitLoop block.

This matters because the existing clamp uses CMOVNS (the sign bit), and the
exit uses SUB's signed flags. Treating those as an ordinary unsigned minimum,
or checking only a stored negative result after signed overflow, is insufficient.
The shortcut changes no guest PC, GPR, device, memory word, pending event or
emulated-state layout beyond the same cycle/budget bookkeeping as native code.
It does not skip the EE/IOP synchronization points or stop the IOP thread.

## Verification

`sh tests/iopidle/build.sh` compares the helper with native x86-64 assembly
implementing the existing emitted arithmetic and exit flags. Boundary cases and
one million seeded random inputs cover budgets, event deadlines and wraparound.
Other checks reject changed compiled identities, raw aliases, JALs, different
jump targets, non-NOP delay slots and cleared cache entries. The reference runs
with the appropriate SysV or Win64 argument convention.

An additional live-core debugger check clears the active idle block, verifies
that it reaches native recompilation, then resets the cache and verifies that
the original entry point is restored. Real-game video/audio comparisons and
separate parent/candidate timing runs check the integrated behavior.

The removed work is native-frame register saves/restores and dispatch on
eligible entries. No guest payload copy is removed or added. Win64 saves
additional nonvolatile GPRs and XMM6-XMM15 in that frame; benefits can therefore
differ from SysV. Report whole-core timings rather than inferring FPS gains
from the number of skipped entries or saved register copies.

## Scalar Win64 IOP entry frame

The IOP's emitted arithmetic, memory and dispatch paths use GPRs. Its shared
allocator uses X86TYPE_PSX rather than the EE vector-register paths. Interpreter,
GTE, memory, HLE and event helpers are ordinary ABI calls: if their compiled C
uses nonvolatile XMM registers, the helpers preserve those registers themselves.
The IOP entry therefore uses a scalar frame that retains nonvolatile GPRs,
32 bytes of Win64 shadow space and call alignment without saving XMM6-XMM15.
EE/VU entry points retain the full SIMD-preserving frame. SysV emitted frames
are unchanged. Adding direct SIMD use to the IOP would require revisiting this
contract before using any nonvolatile vector register.

Each native IOP entry removes ten 16-byte stores and ten 16-byte loads
(320 bytes of architectural stack traffic), plus 160 bytes of frame capacity.
This describes register-save traffic, not game-data copies or DRAM bandwidth.
The idle shortcut and this frame change are complementary: the smaller frame
helps calls that still require native IOP execution.

The emitter suite exercises both frame types. Its scalar fixture touches all
four shadow-space slots in a nested Win64 call, checks call alignment, clobbers
nonvolatile GPRs inside the generated frame, and verifies that all ten
nonvolatile XMM values reach the caller unchanged. The full-frame fixture still
overwrites all sixteen vector registers and requires their restoration.
