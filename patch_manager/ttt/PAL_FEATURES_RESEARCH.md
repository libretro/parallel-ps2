# PAL FPS Unlock and Code Optimizations

Exact SCES-50001 CRCs 0DD8941C (1.00) and D07E8F35 (2.00) have separate
restore/callback guards. OFF restores the original 50 Hz loop. Explicit
60/90/120 changes presentation cadence while the accumulator advances
simulation at 50 Hz. Enhanced display with FPS disabled also stays 50 Hz.
This preserves both elapsed time and the original round-countdown pace.

The guarded generator verifies SHA-256 identities of all five original
USA tables before applying explicit semantic relocations. It rebuilds the
PAL pose helper from shared C/assembly, pins code end FC4D0 and cache end
FDD00, and checks the common ABI. The 60 Hz helper uses the same snapshot
ownership and interpolation as 90/120. The native profile selects PAL
fighter/global addresses and projection 4377E0, and accepts only its own
marker pair. USA generated helpers stay unchanged.

Seven cursor accesses F8738/F875C/F87B0/F883C/F8840/F8880/F888C keep
member offsets 0/4. A linear LUI tracker crosses an unrelated branch and
would incorrectly add 3F00; this stalled simulation. The direct regression
fails with those bad offsets and passes with the corrected shipped words.
Raw pointer descriptors FA2A0..FA3E0 relocate as data; float constants are
preserved. The PAL display field-read override composes FPS with existing
512-row progressive movies. No per-frame table conversion is performed.

Validation: all 42 restore words match the two retail ELFs. PAL 1.00 at
50/60/90/120 advances 500 logic ticks over 10 emulated seconds; visible
elapsed time advances 10 seconds, and round timer 47->39 matches stock.
PAL 2.00 with paraLLEl-GS/Cable at 60/90/120 counts 100 ticks per two-second
window. Native and guest-only 60 Hz cases pass. New-state reloads change
rate and return OFF. Stage mode-8 and LZSS tests cover both PAL revisions.
Native VU1 retains its existing content guards. Full game completion,
physical Windows GPU timing and full movie/audio synchronization remain
outside this validation.

## Floor visibility on extra presentation frames

PAL 2.00 School at 120 FPS restores stale pre-logic floor transforms and
then interpolates a render-derived floor descriptor. The supplied state
loses the foreground floor on extra presentation frames even with the
original VU provider. Skip the first-64-byte floor restore at F8710 and
skip the floor interpolation descriptor at F8B94, retaining live transforms
from the game render pass. These two guarded helper changes also apply to
PAL 1.00 and all supported PAL presentation rates (60, 90, 120). The
50 Hz simulation remains unchanged. This mirrors the independently verified
Japanese 3.00 ownership fix; no native floor hook or new render effect is
introduced.
