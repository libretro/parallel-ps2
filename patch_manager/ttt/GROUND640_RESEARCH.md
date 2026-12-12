# Whole ground VU1 batch 0x640

The exact 84-instruction program at micro-PC 0x640 through 0x693 is shared
by the Beach stage's grass and terrain. Selectively suppressing material
pass 0 removes the grass and pass 1 removes the terrain; both dispatch this
same program. Other objects, including palms, barrels and spectators, use
separate paths. The program's XXH64 fingerprint is A2DE0E9A4236874A and its
SHA-256 is fbd4f7c54a203c6ea1ccb87386dc20433d69b2b82465b6e83b7c4b78eabb1ce2.

This batch interpolates eight control vectors, projects the resulting
positions, computes fog and texture coordinates, clips vertices, and builds
complete three-quadword vertex packets. It is not fighter bone skinning or
an alternative GPU renderer. It ends at micro-PC 0x694; continuation stays
on the original provider until a supported entry is reached.

Admission checks the whole microcode fingerprint, existing provider/FP
requirements, VF0/VF1/I constants, VI12/VI13 masks, metadata bounds and all
used numeric inputs. Input and output remain in VU architectural memory;
accepted input chains fit within 256 quadwords and at most 62 vertices.
The VU owner borrows inputs through this synchronous call. Projection is
computed once during admission, cached in bounded stack storage, and reused
after the prior GIF packet has been published. A rejected admission changes
no architectural state and uses the original VU implementation.

The native packet builder preserves carried/delayed first and last vertices,
strip chains, empty packets, clip history, registers, pending Q, cycle count
and final PC. The measured cycle formula is 48*N + 18*S + 18, minus two for
a terminal empty segment. No runtime allocation, lock or pipeline creation
is introduced. No CPU/GPU pixel copy is added or removed. The existing GIF
snapshot remains because the asynchronous GS consumer can outlive reuse of
VU output memory; checked projected positions avoid recomputing validated
math rather than staging an additional packet representation.

Initial oracle validation captures input and output at the real VU dispatch.
Across 64 baseline, 64 terrain-only and 64 grass-only batches, every byte of
16 KiB VU memory and the 1680-byte register structure matches the native
kernel. Independent scalar and NEON implementations match captured results.
Synthetic tests cover fixed expected packets, empty and multiple strips,
delayed vertices, exact cycles, floating-point state restoration, range and
numeric rejection, and unchanged architectural state on rejection.

Controlled live runs retain all other Code Optimization settings and switch
only this program between native and guest execution. Three timing pairs
have identical 73,788 dispatches and 91,041,658 emulated cycles per two-second
window. CPU time measured on the executing thread around the complete program
averages 86.81 ms native versus 109.58 ms guest, a 20.8 percent reduction for
this component. Final images and simulation clocks match. These measurements
use Linux software Vulkan; they do not establish physical-GPU or end-to-end
frame-time gains, whole-game coverage, or new vegetation detail.

Clean final harnesses contain no obsolete FPS helper edits. A moving Beach
sequence at Cable MAX FX, 32:9 and 120 presentation FPS preserves 360
simulation updates in six seconds. PAL 1.00 Beach exercises 59,620 native
batches plus 2,780 conservative fallbacks with identical output and 100
simulation updates in two seconds at 60 presentation FPS. The supported
microcode bytes are identical in USA 1.00/2.00, PAL 1.00/2.00, Japan 3.00
and Korea retail ELFs. Live coverage is not claimed for every stage or
revision. Early Japanese revisions have no matching program and remain
excluded by the native VU capability whitelist.

The source adds an included implementation rather than a compilation unit.
Scalar, SSE2 and ARM64 NEON packet tests, address/undefined sanitizers and
MinGW executables pass; unsupported providers retain the original path.
The largest compiled native stack frame is 1712 bytes. The allocation audit
passes, including its deliberate negative check.
