# Korean interpolated FPS support

SCPS-56002, executable CRC D73A8856; ELF SHA-256
1a22641fb8eeb603b3015dbe4eee77898e3f0476f54581cf7fcdd09610747ed8.
The 90/120 values add interpolated presentation while retaining retail
60 Hz simulation. They do not implement a variable simulation timestep.
The native448 Display component, regional I/O/cache and Code Optimizations
remain independent. Korean native ground rendering and MAX effects remain
outside this component.

## Inlined main loop

The Korean simulation dispatch is inlined at3581C4..35830C. Its real-only
wrapper saves RA/S4, calls35C990 and3B1D80, establishes S4=500000, then enters
the retail mode dispatch at3581D0. The join calls357CD0 and restores S4/SP.
Normal execution rejoins358310; interpolated execution skips the one-shot
exit-flag block and rejoins358324. Thirty-eight mode paths, including signed
and out-of-range values, were compared with an instruction-level interpreter.

The wrapper owns seventeen immutable words FFF40..FFF80, immediately after
the existing sixteen mutable FPS words FFF00..FFF3C. It adds no new reservation.
FA2A0..FA2E4 is packet-replay descriptor data, not spare code space. Pose code
ends FC4D0 and its mutable cache ends FDD00. The existing snapshot bounds are
retained. All4435 immutable words have unique addresses; tests cover each
individually corrupted word.

The whole35C990 input-event reseed helper belongs to the logical frame.
Leaving it before the dispatch caused SDK srand to run on an additional
render frame. The actual SDK seed is [4F22E0]+A8=4F2098. The original timer
entropy is retained in production. Controlled input comparisons replace only
the SDK srand argument in the test frontend, to compare identical entropy.

## Regional addresses and generated pose

Korean GP is5F98F0, compared with USA v2 GP5FD0F0: both relevant address
biases are3800. Fighter records start875E40/8816E0, stride B8A0; camera
projection is43BEC0. Camera storage and static data around41Fxxx use their
independently mapped locations. Encoded word indices are relocated by
3800/4, not by3800. Both lookup and snapshot-restore copies of those indices
were audited. Low-immediate relocation cannot follow a high register across
another branch path: a member access LW4(a2) must remain a member access.

The generated guest helper preserves all existing code/cache boundary labels.
Native service uses entry357E88 and post target39B760. Korean BREAK markers
are02348A0D/02348A4D, recognized without changing ordinary BREAK exceptions.
Native and guest paths retain the same canonical simulation state and pixels.

The audited legacy source is the USA arrays from commit
286bcc113105bdd17cd765a8437ff03ee192a162. The extracted JSON SHA-256 is
3d93419d683a8296d0175810767e9098f75e5f00cbb2a36ef6414123aac5c8df.
Do not silently regenerate from later legacy tables: the later reseed-tail
wrapper uses the same CRC-exclusive FFF40 area; Korea already owns its own
logical wrapper and must not inherit that additional call.

## Boot and state ownership

PrepareFPSBootProfile verifies the exact ISO boot executable and fourteen
retail instruction words independently of Display Enhancements. The latch is
established before game FPS/cadence selection. Ownership is checked before
LoadPatches at EE entry and before game-start patch application. An unverified
profile selects no FPS writes and no increased cadence; independent features
and user patch lists are retained.

State preflight runs immediately after state_read, before Display/heap writes
or patch-list rebuilding. It accepts a stock image with zero owned code, or a
complete known immutable90/120 image. Native/guest entry/post variants must
match. The movie parity instructions are a joint Stock/FPS/native448 pair;
the native448 pair additionally requires the compatible Display configuration.
Mutable pose caches and snapshot progress are excluded from code identity.
Their existing bounded native validation/fallback remains in force.
Clean stock adoption also requires zero FPS progress words and zero pose
cache. Owned phase values admit the helper's bounded store-before-subtract
transient and retain their thirty-unit step; the real-frame flag is boolean.
The requested option is read directly during pre-entry autoload, where the
running cadence may still belong to the BIOS.

Owned state imports require the same FPS value. Cross-rate and FPS-OFF
imports are rejected before writes: migration of a saved PC inside a native
BREAK helper and its pending pose restore is not claimed. A clean stock state
can adopt an enabled rate. Code Optimizations may change at the same FPS;
the supported native service retains its guest fallback.

Boot preflight is separate from state preflight: an actual ELF-entry restart
may validate a complete retained payload before patch setup. Other regional
profiles currently pass through the shared dispatcher until their own guards
are added; this component does not claim to guard their state layouts.

## Validation evidence

At equal600 logical ticks, controlled press/release input at60/90/120 produced
identical94528 fighter bytes,4096 camera bytes and8 SDK-RNG bytes. Continuous
walking was also exact. Native120 and guest120 produced identical canonical
state and final pixels.

An actual snow-stage Arcade combat fixture reached the same logical counter
4662 at60/90/120. Stage elapsed time advanced from7.18 to17.20 seconds in each;
the round timer moved54 to46 with the same hit pauses. All fighter, camera
and SDK-RNG bytes were identical without replacing entropy. Only hardware
render timing telemetry and presentation particles differed.

Cold movie captures passed Vulkan and paraLLEl-GS at120, with Display enabled
and an independent Display-OFF boot. Clearing the verified-boot latch with
the120 option still requested produced60000mHz and no owned FPS-code writes.
Same-CRC mutations at each of the fourteen file-backed words were rejected.
Corrupt serialized helper code was rejected before repair, including when
FPS-OFF was requested, and the existing state rollback restored the machine.

tests/koreafps covers complete/partial images, every immutable word, unique
address ownership, all cross-mode parity half-pairs, unsupported boots,
truncated RAM, exact-rate policy and mutable-cache separation. Native pose
and BREAK tests include Korea. Native C89, ASan/UBSan, ARM64/QEMU and native
Windows execution of the MinGW build passed; changed units also passed
MinGW and Apple C89 syntax checks.

The generated R5900 C frames peak at416 bytes (recursive stage240 bytes);
entry assembly saves192 bytes. Parent chains are bounded and checked before
render staging. Measured Xiao/Yoshi rigs both have maximum depth10. This
preserves the established hierarchy coverage instead of imposing a new
arbitrary rig-depth cutoff. Reproduce the Korean helper with
python3 patch_manager/ttt/pose/build_korea.py --check.
