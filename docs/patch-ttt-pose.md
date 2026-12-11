# Tekken Tag Tournament: fighter pose interpolation

The USA executables (SLUS-20001, CRCs 67454C1E and E84C9242) use this helper during
active combat when FPS Unlock is 90 or 120. There is no additional
option. OFF and 60 retain their existing patches and execute no helper.
System Memory, HLE Emulation, Expansion RAM Enhancements, Fast I/O and
Code Optimizations do not gate the interpolation itself. Enabling Code
Optimizations selects a native presentation-math implementation on SSE2
and AArch64 hosts; Off retains the guest helper. All addresses fit retail EE RAM.

The animation decoder and combat simulation still run at 60 ticks per
second. This changes presentation between completed ticks. It does not
invent additional attack, collision, input or animation events, remove
the existing interpolation delay, or make the authored animation update
at 90/120 Hz.

## Representation and ownership

Each of the two active fighter records has a root transform, 98 base
joints and up to 64 model-specific procedural skin/shadow joints. The helper derives local affine transforms from the
previous and current final world transforms. This includes the game's
animation blending and procedural adjustments, rather than interpolating
only an early decoded keyframe.

QR decomposition separates rotation from authored scale and shear.
Rotations use normalized quaternion interpolation along the shortest
hemisphere; translation and the six scale/shear coefficients interpolate
linearly. The hierarchy is rebuilt in parent order, including forward
parent references. Projection and lighting transforms are derived again
for the interpolated base-skeleton pose. Procedural accessory joints keep
the legacy world pose and receive consistent projection/lighting only:
interpolating their spring poses would feed presentation back into later
secondary-animation updates. Nearly unchanged local bases retain
their existing quantization rather than repeatedly normalizing a static
limb.

The EE thread owns all temporary state. It borrows the FPS patch's
existing previous/current snapshots; no second full fighter snapshot or
additional restore-log entry is made. Fixed storage holds at most 163 affine transforms per side. Preparation writes the blended locals directly;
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

The first affine buffer occupies DE000..DFE8F, reserved from the tail of
previous restore-log storage. The log now occupies CC200..DDFFF. Side 1
keeps 99 affine slots beside the linked code and 64 at CAF00..CBAFF,
after the extended snapshots. Fighter 0's snapshot gains 512 bytes so
its last procedural joint is covered; fighter 1's snapshot consequently
moves by 512 bytes. Code starts at FA408; metadata follows linked code. The linker and generator reject any
layout reaching FE000, where Code Optimizations starts. Mutable state is
NOLOAD storage: the constant patch table must never overwrite it each
vertical blank. Everything persists in guest RAM and is serialized with
it. The FPS snapshot generation is 9; an older generation resets the
new restore flags before the original FPS code reseeds its snapshots.
Use the same build and options when loading states.

Parent links must match between snapshots, remain within the fighter's
active model's 98..162 joints/root, and reach the root within 162 links. Model changes, root
teleports, camera cuts and invalid roots retain the existing guarded
interpolation. Menus, entrances and loading also retain it, keeping their
timing and leaving the extra work for combat. Large rotation or reflection
discontinuities preserve the current local basis. Authored collapsed
joints retain their shape; a branch whose parent cannot be inverted keeps
the legacy world transform while regenerating its projection and lighting. Invalid output rejects the entire side.

## Building and testing

Sources are in `patch_manager/ttt/pose/`. `generated.h` contains
hook addresses; `generated.inc` is an initializer fragment shared by both
rate tables. Regenerate with GNU mipsel GCC/binutils (checked with GCC
12.4):

```sh
python3 patch_manager/ttt/pose/build.py
python3 patch_manager/ttt/pose/build.py --check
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
162-link hierarchy.

Synthetic tests cover 3D quaternion extraction, shortest-arc interpolation,
affine inverse/scale/shear/reflection, hierarchy and forward references,
90/120 phases, bone lengths, projected GS depth, collapsed branches,
invalid topology/camera/model/root, full restore logs and byte-exact
restoration. Patch-table tests cover hook placement, generation reset,
EE64 entry encoding, retail-rate exclusion and mutable-state isolation.
They contain no game, BIOS or captured asset payload.

## Native presentation math

`patch_manager/ttt/native_pose.c` compiles the same bounded pose
algorithm as C and uses SSE2 or NEON for four matrix rows at a time.
Code Optimizations substitutes three call/jump words. Two fingerprinted
BREAK instructions in existing alignment space identify the service;
ordinary BREAKs, delay slots and mismatched code keep CPU exception
semantics. Disabling the service resumes the guest wrapper. Other games
have no service hook. No animation decoder or original VU skinning
program is replaced by this adapter.

All persistent state, including active joint counts and restore flags,
remains in saved guest RAM. Native stores first invalidate/unprotect RAM
through the normal CPU write-range callback. No host pose snapshot,
allocation or lock is introduced; existing DMA fences and integer restore
copies remain necessary for asynchronous consumers. The service leaves
guest registers and emulated clock state untouched. It removes the guest
instruction cost of our added interpolation rather than executing the
original game faster than its normal simulation cadence.

Native presentation arithmetic uses IEEE round-to-nearest with separate
multiply/add operations and restores the caller's FP control/status. Its
SIMD results match the portable scalar C reference in synthetic tests.
They are not promised bit-identical to PS2 FPU arithmetic: tiny render
rounding differences are possible. Original gameplay fields and restored
render records must still match exactly. Unknown host FP architectures
retain the guest implementation.

`tests/tttnativepose` checks scalar/SIMD equivalence, all caller rounding
modes, serialized cache layout, write barriers and corrupt adjacency.
`tests/tttnativebreak` checks the real CPU BREAK dispatcher, exact register
preservation, fallback and delay-slot exceptions. The pose fixture covers
all model counts 98..162 and exhausted legacy logs.

## Camera matrix coherence

The FPS table groups the 256-byte camera block at 0x433400 as four
16-word matrices with a 64-byte stride. This preserves its snapshot size
and order while using the existing complete-matrix interpolation path.
Scalar discontinuity rejection is inappropriate for these coefficients:
a smooth camera turn can cross zero, and mixing a newer rotation term
with blended translation makes stationary fighters jump on intermediate
frames when their poses are projected again. The existing whole-camera
cut guard, numeric checks, restore log and DMA fence remain in place.
This applies to both 90 and 120 Hz, with native pose math enabled or off.
The patchmanager camera regression executes the shipped guest loop and
checks all 64 coefficients, snapshot advancement and exact restore entries.

USA 1.00 uses a separately rebuilt guest body and service-marker pair.
Its game-owned data addresses are 256 bytes lower; the host adapter
selects that bias while the EE is quiescent. Synthetic native/scalar
fixtures cover both profiles, and the USA 2.00 generated body stays
byte-identical. See patch_manager/ttt/USA1_FEATURES_RESEARCH.md.
