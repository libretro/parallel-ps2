# USA 1.00 FPS Unlock and Code Optimizations

Supported identity: SLUS-20001, executable CRC E84C9242. USA 2.00
(67454C1E) retains its original tables and helper. Other regional builds
are not enabled by this change. OFF and 60 restore the eleven original
USA 1.00 FPS hook words. 90/120 retain 60 simulation ticks per second
and interpolate presentation, including the complete pose helper.

USA 1.00's equal-sized data sections are 256 bytes below USA 2.00's;
its text is not shifted uniformly. The port maps each hook and target
individually. Nineteen write addresses move; the stage entry's two words
stay at their existing addresses. The 21 original FPS/optimization hook
words are checked against the regional ELF during local validation.

The snapshot descriptor table contains guest pointers, not instructions.
Its pointers must move with the data sections, while masks, counts,
strides and the following float pool remain bit-identical. Indexed buffer
references also need their displacement changed after address arithmetic.
These distinctions are covered by the regional table test.

`generate_usa1_features.py --check` compiles the five source tables with a
host C compiler, checks their SHA-256 guards, and applies explicit guarded
site/word relocations. Any source-table change requires re-auditing the
port. The R5900 pose helper is independently rebuilt from the shared C
and assembly with the six data addresses, four restore addresses and
return target retargeted. Its code/cache layout must match the common
layout; its own BREAK markers fingerprint the regional body. Generated
code is immutable patch data, not a runtime translation buffer.

Code Optimizations includes stage pass batching with the mode-8 cutscene
guard, field-strip batching, the overlap-safe LZSS loop, content-guarded
native VU1 math, and native pose math on SSE2/AArch64. The native pose
service selects a regional address bias only while the EE is quiescent.
The CPU accepts both helpers' exact service markers; the service checks
the selected marker pair and helper protocol before touching guest RAM.
Ordinary BREAK and delay-slot exceptions retain their existing handling.

The progressive movie field-read override is retargeted too, so selecting
90/120 does not undo USA 1.00's progressive movie setup. The USA 1.00
display profile accepts its new ordinary Patch Manager index as well as
the existing regional-only index. Cache, Fast I/O and TOOL policies retain
their separate CRC guards. No new option key or RAM requirement is added.
Use the same build and options when loading newly created FPS states.

Validation uses synthetic table/pose/CPU fixtures in the repository.
Local retail checks count original logic-dispatch calls with a temporary
EE64-preserving diagnostic trampoline outside the snapshot region; that
trampoline is not shipped. Checks separate presentation cadence from
simulation cadence, and exercise both guest and native pose paths.

No pixel or pose staging copy, host allocation, lock or pipeline creation
is added. Existing guest snapshots remain necessary: DMA consumers may
still read render data while the next logic update waits. The new static
regional tables trade binary data for no runtime table conversion/copy.
No frame-time or whole-game compatibility claim follows from these checks.
