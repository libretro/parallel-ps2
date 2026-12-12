# Korean Code Optimizations

SCPS-56002 CRC D73A8856 has independent Code Optimization capability, without
claiming the still-unported FPS or progressive-display paths. A stale120FPS
setting stays ignored and the FPS control stays hidden. Unknown serial/CRC
pairs get no Korean instruction writes or native VU1 activation. Existing
US/PAL/JP3 capability and Ridge Racer V paths retain their original selection.

The complete .vudata section is 5910 bytes, SHA-256
cbd9fdcd3e23aed494ad8c7a8afc6f3c2d7bdb3dc8079b51281d3ff6b322ac36,
byte-identical to USA2 and Japan3. The existing native VU1 provider still checks
the actual loaded microcode, input geometry, architectural status and lifetime
before a batch. Unsupported calls use the original VU1 provider. No Korean
stage batch reordering or display-strip rewrite is enabled by this component.

The LZSS decoder is at364C88, with its one embedded-image boot caller at367924.
The copy loop uses different registers from USA2: sourcea3, destinationa1,
countert1 and lengtha2. Replace its seven-instruction per-byte counter loop by
a forward end-pointer loop with five instructions per byte and two exit NOPs.
Every store is still a byte, including distance1 overlap. Lengthzero maps to32
before entry, so the old empty-length branch is unreachable for legal tokens.
The six changed words have exact retail originals and OFF restores all six.
The standalone verifier requires the exact ELF SHA and checks those originals
and the shared VU1 payload. The test executes both actual word streams with
branch delay slots for every distance1..2048 and length1..32:131072 cases.

Live School captures on the Korean stock field mode show identical ON/OFF
frames with FPS59.940056 despite a requested120 value. The Code Optimizations
control is visible while FPS is hidden. A diagnostic two-second window accepts
96758 native batches: PC564 skinning46080, PC50 mesh27480, PC32 initialization
10819, PC3204200, PC3A2 5779 and PC55A2400. OFF retains the original provider.
Diagnostic counters are absent from production sources and cores.

Three alternating normal-core ON/OFF trials read the EE worker's Linux CPU
clock (the audited Linux sthread starts with pthread_t; no core instrumentation).
OFF means5.266878/5.211748/5.181389ms perframe, ON5.045487/4.974048/5.157196.
The median reduction is about3.2 percent. These short software-Vulkan captures
establish a modest EE-work reduction; no physical-GPU or whole-game frame-rate
gain is claimed. Native VU architectural cycle accounting and raster work are
unchanged. No new allocation, lock, pipeline creation or payload copy is added.
The existing VU provider borrows inputs and writes VU memory directly; the GIF
snapshot remains necessary for its asynchronous GS consumer.

Korean main-loop simulation and several draw stages are inlined; old automated
US text mapping covers only11 percent. FPS and display support require semantic
ports rather than publishing those candidate relocations. Stock GS registers
match Japan3: SMODE2=3, DISPLAY=001BF9FF0183227C,640x448 scanout with224lines per
field. That is a geometry observation, not authorization to apply JP3 addresses.
