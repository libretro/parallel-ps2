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

Korean main-loop simulation and several draw stages are inlined. The old
US text mapping covers only 11 percent, so FPS remains hidden until its
simulation/render boundaries are mapped and verified.

## Native 640x448 progressive display

The Korean world already renders 640x448. It differs from Japan v3 despite
matching stock CRTC values: main colour occupies GS pages 0..139, the filtered
224-line output uses 140..209, and the 448-line 16-bit depth surface uses
210..279. Progressive output scans the full-height source at page 0. Existing
filtered-output, depth, shadow and texture owners keep their original layout.
There is no global packet-Y doubling, resolution reduction or new allocation.

All enabled display values resolve to AUTO's native 640x448 baseline for Korea.
MAX depth and MAX FX shadows are not enabled. Both VESA and Cable preserve
640x448; the Korean mode does not claim the other revisions' 640x480/720x480
raster or expanded shadow surfaces. OFF cold boot retains all retail words.

The movie callback uses its own VBlank counter for alternating field parity,
and startup waits for one real VBlank instead of waiting for a progressive
FIELD bit to change. Its destination rectangle heights double while texture
UV extents remain original. Both movie fields weave into the first surface;
the second field uses the same source origin and half-texel phase. Exact retail
originals for all nineteen changed instructions are checked by the ELF verifier.

Boot writes accept only a complete retail or complete native installation.
Mixed, corrupt or short buffers fail before any write. Normal frames add no
patch writes or helper work. Resume accepts only the entire immutable native
installation; existing state metadata rejects a different display/output mode.
No code/data helper, payload copy, allocation, lock or pipeline creation is added.

Cold captures reach the opening movie, character selection, VS screen and
School. The movie retains all 448 destination lines. Fresh-process command-list
captures show four complete rows and the blue fill meeting the inner lower frame.
A Namco fade sampled every five frames covers the entire 640x448 canvas and
reaches exact black. Native output does not depend on the asynchronous filtered
copy finishing before scanout. The actual scene and GUI render paths are retained.
