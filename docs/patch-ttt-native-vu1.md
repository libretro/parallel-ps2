# Tekken Tag native VU1 batches

Code Optimizations recognizes the USA game's object/matrix setup (`0x032`),
lighting setup (`0x55a`), and lit two-matrix VU1 program (`0x564`). Their
complete 19-, 6-, and 77-instruction signatures must match before a batch
uses native C/SSE2. Other programs, signatures,
unsupported numeric inputs and accuracy settings retain the original VU implementation.
The mesh program and the other VU0/VU1 paths are not replaced by this step.

## Execution and timing

This is a provider around the existing VU1 recompiler, with its original
lifecycle and fallback methods. Code Optimizations off selects the original
provider directly. The wrapper is rebound after a CPU implementation change;
provider changes drain outstanding VU1 jobs before publishing a new owner.
Interpreters and unsupported hosts keep their original providers.

With MTVU enabled, the batch runs on the VU1 worker. With MTVU disabled,
it runs on the EE host thread and avoids an MTVU job handoff. This does not
assume that serial execution is faster: it also gives up VU1 parallelism.

The native program copies segment headers, applies two weighted matrix
influences, computes lighting, perspective and fog, and writes ST/Q, RGBA
and XYZF2 packets. It preserves all architectural vector/integer registers,
the accumulator, pending division state, restart PC and retired cycles.
It uses the original XGKICK transfer, pipeline-clear and completion paths.
Non-MTVU cycle stealing advances EE/VU0 clocks by the original amount.
Interrupted pipeline states, short execution budgets, accurate XGKICK and
nondefault precision or unoptimized status-flag paths retain the recompiler.

## Ownership and copies

VU input and palette matrices are borrowed from architectural VU memory
for one call on its owning thread. Input bounds precede output and used
matrix blocks cannot intersect output. Numeric and layout validation
finishes before XGKICK publishes the previous batch. The proved source
remains unchanged until the infallible publishing pass completes.

A bounded 688-byte projected-position array retains validated calculations
instead of computing the same positions again. It is not a packet snapshot.
Matrices are read directly for arithmetic; their required final register
view is published once per complete program. The kernel writes the final packet
representation directly into architectural VU memory. It allocates nothing
and adds no locks or full-batch copies.

The existing VIF/MTVU input snapshots and asynchronous GIF/GS packet
snapshots remain. Their consumers can outlive the producer's reuse of
memory. Removing them would need a separate lifetime proof, not merely a
pointer in place of a copy.

## Arithmetic and portability

Multiply/add order remains separate and non-fused. Scalar C and SSE2
arithmetic variants are built against the same synthetic expectations.
Saturating float-to-integer conversions also cover unused pipeline history
written before the first live vertex. Host FP control/status is restored.
The initial execution provider is x86-64; other hosts retain guest code.
Compile-time layout checks protect the VU state interface.

`tests/tttnativevu1` covers packets, registers, cycles, multiple/empty
segments, bounds and numeric rejection, FP restoration, and provider
fallback/lifecycle. Captured game batches are used only privately for
comparison; no game code, assets or captured matrices are test fixtures.
