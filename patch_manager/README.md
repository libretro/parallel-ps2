# Game patches

`patch_manager.c` dispatches options and serial matching. Game-specific
patch tables, native helpers and generated guest code belong in per-game
folders:

- `ttt/`: Tekken Tag Tournament USA, including expansion RAM,
  Fast I/O, Code Optimizations, native VU1 batches and FPS presentation helpers.
- `ridge_racer_v/`: Ridge Racer V tables shared by its supported serials.

`patch_manager.h` is the public interface; `libretro/patch_manager.h` is a
compatibility include for existing frontend/renderer users. The generic
PNACH interpreter remains in `libretro/patches.c`.

Generated words must be regenerated from their source and checked. Keep
mutable guest scratch out of patch-word tables. Each game retains its
serial/CRC guards, bounded storage, option gating and fallback behavior.
