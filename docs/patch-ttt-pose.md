# Tekken Tag Tournament: fighter pose interpolation

The USA executable (SLUS-20001, CRC 67454C1E) uses this helper during
active combat when FPS Unlock is 90 or 120. There is no additional
option. OFF and 60 retain their existing patches and execute no helper.
System Memory, HLE Emulation, Expansion RAM Enhancements, Fast I/O and
Code Optimizations do not gate it. All addresses fit retail EE RAM.

The animation decoder and combat simulation still run at 60 ticks per
second. This changes presentation between completed ticks. It does not
invent additional attack, collision, input or animation events, remove
the existing interpolation delay, or make the authored animation update
at 90/120 Hz.

## Representation and ownership

Each of the two active fighter records has a root transform and 98
render joints. The helper derives local affine transforms from the
previous and current final world transforms. This includes the game's
animation blending and procedural adjustments, rather than interpolating
only an early decoded keyframe.

QR decomposition separates rotation from authored scale and shear.
Rotations use normalized quaternion interpolation along the shortest
hemisphere; translation and the six scale/shear coefficients interpolate
linearly. The hierarchy is rebuilt in parent order, including forward
parent references. Projection and lighting transforms are derived again
for the interpolated world pose. Nearly unchanged local bases retain
their existing quantization rather than repeatedly normalizing a static
limb.

The EE thread owns all temporary state. It borrows the FPS patch's
existing previous/current snapshots; no second full fighter snapshot or
additional restore-log entry is made. Two fixed 99-by-12-float buffers
hold affine transforms. Preparation writes the blended locals directly;
validation reuses those same slots for world transforms. The complete
side is validated before any live render word changes. The final pass
reuses the validated world transforms.

The old interpolation log restores first. After its existing DMA fence,
an integer-only bridge restores the root and 44 render words per joint
from the immutable current snapshot, comparing before storing. These
copies must remain: the guest's DMA reads live render data asynchronously,
and subsequent combat logic must see the exact original bytes. Collision
matrices, local animation data and gameplay fields are never written by
the helper. No heap storage or lock is introduced.

## Bounds, discontinuities and states

The first affine buffer occupies CAD00..CBF8F, after the old snapshot and
before the restore log. Code starts at FA408; the second buffer and
metadata follow the linked code. The linker and generator reject any
layout reaching FE000, where Code Optimizations starts. Mutable state is
NOLOAD storage: the constant patch table must never overwrite it each
vertical blank. Everything persists in guest RAM and is serialized with
it. The FPS snapshot generation is 8; an older generation resets the
new restore flags before the original FPS code reseeds its snapshots.
Use the same build and options when loading states.

Parent links must match between snapshots, remain within the fighter's
98 joints/root, and reach the root within 16 links. Model changes, root
teleports, camera cuts and invalid roots retain the existing guarded
interpolation. Menus, entrances and loading also retain it, keeping their
timing and leaving the extra work for combat. Large rotation or reflection
discontinuities preserve the current local basis. Authored collapsed
joints retain their shape; a branch whose parent cannot be inverted keeps
the legacy render transforms. Invalid output rejects the entire side.

## Building and testing

Sources are in `libretro/patch_manager/ttt_pose/`. `generated.h` contains
hook addresses; `generated.inc` is an initializer fragment shared by both
rate tables. Regenerate with GNU mipsel GCC/binutils (checked with GCC
12.4):

```sh
python3 libretro/patch_manager/ttt_pose/build.py
python3 libretro/patch_manager/ttt_pose/build.py --check
bash tests/tttpose/build.sh
SANITIZER=address,undefined bash tests/tttpose/build.sh
bash tests/patchmanager/build.sh
```

The wrappers preserve the game's EE64 callee-saved registers, argument
registers, GP, callee-saved FPRs and FCR31. Literal SD/LD encodings avoid
O32 assembler register-pair macros. R5900 SQRT reads Ft, unlike standard
MIPS; scalar comparisons also need the EE ordered encodings. The generator
checks these instructions, rejects unsupported FP operations, external
runtime dependencies and stack frames over 4 KiB, and excludes BSS from
the emitted patch words. Recursive traversal is bounded by the validated
16-link hierarchy.

Synthetic tests cover 3D quaternion extraction, shortest-arc interpolation,
affine inverse/scale/shear/reflection, hierarchy and forward references,
90/120 phases, bone lengths, projected GS depth, collapsed branches,
invalid topology/camera/model/root, full restore logs and byte-exact
restoration. Patch-table tests cover hook placement, generation reset,
EE64 entry encoding, retail-rate exclusion and mutable-state isolation.
They contain no game, BIOS or captured asset payload.
