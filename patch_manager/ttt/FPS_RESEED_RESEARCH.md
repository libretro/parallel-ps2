# Input reseeding follows simulation cadence

The pre-logic stage tail calls an input-triggered RNG reseed helper on every
render. Its condition is merged input, not a game-mode flag. At unlocked FPS,
extra renders must not reseed either RNG before the next simulation step.

Keep the original helper and its entropy sources. Route only its tail through
a ten-instruction wrapper at FFF40..FFF67, after the existing sixteen mutable
words FFF00..FFF3F. Read the same FFF30 planned-step flag as the other three
pre-logic gates. A zero flag returns directly; otherwise tail-call the complete
original helper. Preserve the retail SP+=16 delay slot at the patched tail.
There is no new stack use, allocation, lock or copied buffer. Off/NTSC 60 restore
the exact original tail; PAL 60 retains its 50 Hz simulation and needs this gate.

Independently checked retail tails/helpers:
USA2 3578E8/35C370; USA1 357890/35C318; JP3 357850/35C260;
PAL1 3578E8/35C388; PAL2 3578E8/35C370. Existing guarded regional generators
reproduce every new relocation and keep their original code/pointer guards.

Regression test interprets the actual emitted MIPS instructions, including
delay slots, and checks both planned-phase decisions, target addresses, RA/SP
and off words for all five profiles and rates. Main payload remains contiguous; the new
wrapper has exactly 10 unique aligned words. Wrong-phase, missing-hook and wrong
regional-target mutants fail. C89/native, ASan/UBSan, ARM64/QEMU and native
Windows MinGW tests pass. Linux fullCMake and MinGW/Apple unit shapes pass.

PAL2 supplied-state fixed-entropy input reproduction over 500simulation steps:
old 120 invokes helper 1,199 times, including six extra input-triggered reseeds.
New 60/90/120 each invoke it 500 times, with the same three input events; all 94,528 fighter
bytes,4,096 camera bytes and SDKseed match. Old 120 differed in 45,658 fighter bytes,
64 camera bytes and SDKseed. Test-only SDKseed argument override is in the
frontend/diagnostic core, never production tables or code. A 150-tick PGS 120
input run likewise has no extra reseeds. JP3 stock-state tests at 60/90/120 match
allfighter/camera bytes after 300 steps; the initial partial original loop is
retained and both real input events are sampled once per step.

The tests do not promise identical random outcomes across real machines or
frame rates: the original timer-derived entropy is deliberately retained.
This changes no VBlank rate, timestep, interpolation or rendering quality.
Importing an FPS-owned state into FPSOFF is outside these fixed-mode proofs;
original tail-word restoration is checked independently. No claim is made
about all stages/endings or every possible input sequence.
