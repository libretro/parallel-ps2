# Ridge Racer V enhancements

The display profile is restricted to these independently checked executables:

| Region | Serial | CRC |
| --- | --- | --- |
| Japan | SLPS-20001 | 4F9C7FCF |
| US | SLUS-20002 | 06AD9CA0 |
| PAL | SCES-50000 | 5BBC2F40 |

The disc is probed before constructing the renderer. The original flip
instructions, half-line branch and four overlay-loop instructions must also match; an unknown pressing
keeps its native display. No Tekken addresses or buffer layouts are used.

## Display options

`OFF` retains the native interlaced display. `AUTO` follows the same Video >
Display Output Hint used by Tekken Tag. Stock retains native output;
Progressive (VESA) selects 640x480 and Progressive (Cable) selects 720x480.
The progressive profile works with every renderer, software included. `AUTO (MAX)` also increases
depth precision. Both require a content restart. PAL retains its original
50-Hz cadence unless the separate PAL 60fps option is selected.

The stock main scene is 640x224 per field, using PSMCT32 colour and
PSMZ24 depth. The enhanced main scene is rasterized at the selected full
480-line resolution. AUTO retains Z24; MAX uses PSMZ32 with 28 useful
depth bits recovered from the game's packed FTOI4 path. Colour remains
PSMCT32, including alpha. A 32-bit depth storage format does not create
32 bits of source precision.

The renderer reserves eight MiB of private GS storage at boot. It leaves
the guest's registers, queued vertices and texture addresses native and
derives the enlarged views when assembling primitives. Native-layout
colour and Z24 views preserve byte-wise framebuffer effects and the menu
silhouette's auxiliary depth layout. Z24 materialization preserves the
high-byte texture atlas. With paraLLEl-GS, Cable's wrapped depth pages are retained in a
boot-allocated 224-KiB GPU spill buffer while a native colour view uses
those pages; restoration is GPU-to-GPU, including before state reads.
No per-frame CPU framebuffer readback is used for these views.

GSdx lends a boot-allocated vertex/context view to each hardware draw and
restores the native records afterwards. Source and target cache entries
carry explicit physical addresses, independently of the guest TEX0 bits.
At a 1x host scale, decoder culling still uses subpixel extents for the
progressive main surface. Rejecting on the old 224-line integer grid removed
thin distant triangles which cover pixels after the 480-line transform,
leaving sky-coloured holes in the tunnel. Native auxiliary texture draws
keep their original culling rules, as do all unenhanced games.
Its line expansion scales the native pixel footprint independently on
both axes, including the menu's horizontal bands. Native auxiliary depth
is copied on the GPU; a newer Z-swizzled FRAME clear is synchronized into
the depth target first. Boot-selected GIF handlers also let the original
full-height channel copies pass decoder culling; ordinary scene vertices
keep their native scissor. MAX retains packed fractional Z bits in unused host FOG bits, removed before shaders
and native state serialization. The OFF handler family is unchanged.

The software renderer draws the same views into the upper four MiB of its
own local memory, and samples and displays them from there. Points and
lines are drawn as quads of the scaled native footprint, and the native Z24
depth at page 140 is taken from the full height depth before a draw that
tests against it.

In progressive widescreen output the menu silhouette's page-210 mask
copy keeps its original physical width-to-height ratio. Only that
foreground copy is narrowed about the screen centre; its source texture,
the circle backdrop, text and car previews keep their existing mapping.
GSdx and paraLLEl-GS derive this copy from native queued vertices without
changing guest packets or allocating another image. At 4:3 the coordinates
are unchanged.

Progressive output reconstructs the menu's 48x46 and 64x62 binary button
masks as precise ovals at GS subpixel resolution. The generated sprites
sample the original mask's filled centre, retaining its palette colours,
blend, depth and alpha tests. A transparent first rectangle retains the
bitmap's AFAIL=FB_ONLY destination-alpha writes. Lettering remains on the
original textured-sprite path. The exact atlas, three palette addresses,
register state, UV cells and 64x32 destination size must match; other
draws retain their original rendering.

GSdx reuses its existing derived vertex storage with a two-KiB index
table prepared at boot. paraLLEl-GS consumes derived sprites without
changing the guest vertex queue and checks its normal bounded-queue
limits between pieces. Neither path adds a texture, pixel-buffer copy,
shader or pipeline. Native output retains the original masks.

Nearest-sampled indexed UI sprites with an exact N-to-N+1 endpoint
mapping omit the surplus endpoint texel when enlarged. Their original
integer GS sample positions still select the same texels, including the
half-line phase of field-height artwork. This keeps menu button cells
and batched title sprites from extending into their atlas neighbours.
Other UV phases, flipped sprites and filtered or mipmapped materials keep
their original mapping. The existing per-cell clamp remains in place.

GSdx reconstructs verified nearest-sampled field-height UI cells from both
source rows per field sample. Source extents depend on each sprite's span,
not its scrolling phase; shared destination endpoints use the same subpixel
transform, preserving tiled joins and smooth motion. The recovered cell
bounds exclude neighbouring atlas entries.
Filtered, reversed, clipped, mipmapped and unmatched mappings keep their
existing paths. Batched sprites retain one draw; the existing transient
vertex view carries the adjusted coordinates without a new pixel buffer,
texture, shader, pipeline, index table or allocation during play.

Centred atlas cells with the retail linear-minifier/nearest-magnifier pair
also reconstruct their complete rows. The batch is validated before its
transient sampler is made point-sampled, and centre-addressed UVs become
cell edges; unmatched batches keep their original filter. Native full-frame
STQ copies retain their linear filter in the expanded framebuffer view,
including the logo's offset copies, and clamp to the view's visible extent.
The verified 112-line decorative overlay is omitted by its native geometry,
colour, blend and scissor signature. GSdx validates the complete batch;
paraLLEl-GS validates each segment, including reversed endpoints. The unused
ALPHA FIX field does not change this blend. Other line art stays on its
normal path. This removes draws rather than adding a post-processing pass.
These renderer-view rules are shared by the independently guarded Japan,
US and PAL display profiles; no region-specific guest addresses are added.

Indexed UI sprites retain their UV mapping but are bounded against the
texels visible in the native scissor. This prevents enlarged, half-line
endpoints from reading neighboring atlas rows, including the stray
red/white streak below the speedometer. Stock red HUD separators remain.

The full-screen copies of the native auxiliary colour views retain their
linear minification filter when the progressive destination is enlarged.
This prevents nearest magnification from exposing the course-selection
background's high-frequency mesh. The adjustment requires the observed
complete one-to-one sprite and restores the transient sampler afterwards;
subrectangles, other textures and native magnifying draws keep their filter.

The qualifying panel, heading, rule and rank numeral share a left anchor
at 16:9, 16:10, 21:9 and 32:9. The already left-anchored red RANK label
retains its position. Both renderers recognize the same native cells;
paraLLEl-GS normalizes its reversed sprite endpoint order for recognition.
The panel background alone moves down half a native field line so its
lower endpoint reaches row 480. Geometry that has not undergone the
widescreen transform keeps its existing horizontal position.

## Full-height intro colour effect

The original intro colour effect visits 70 framebuffer pages (640x224).
Sending the enhanced scene through that native view discarded detail before
the final three colour contributions were blended back into the scene.

The display profile extends the game's EE-generated page loop to 150 pages
for VESA and 180 for Cable. It retains all 192 byte-lookup quads and three
GS blend quads per page, the game's palette and its changing blend colours.
The final Cable page is clipped by the 720-pixel scissor. A distinct TW8
byte-view descriptor identifies the full-height source; two virtual banks
map to the existing private colour buffers. Texture-cache normalization
of TFX, TCC and CLD does not change this physical address mapping. Final
copy coordinates are already full height and are not scaled a second time.
There is no combined replacement shader or new pipeline.

This removes the native-view downsample/copy-back round trip from this
effect. Native views remain for other guest consumers. The original GS
lookups do more work: 13,650 quads become 29,250 (VESA) or 35,100 (Cable).
The generated DMA loop grows by 16,640 or 22,880 bytes; its shared lookup
templates remain unchanged. This costs host rendering time.

The independently checked EE loop sites begin at 0x247DB8 (Japan),
0x247BA0 (US) and 0x2486F8 (PAL). Loading an older enhanced state validates
all four immutable words before updating any of them, with EE execution
caches invalidated while the CPU is parked. Current states require no
code writes on repeated loads.

## Graphics and PAL 60fps

Graphics Enhancements does not enable AA1. Original intro/menu builder
words are restored for Japan, US and PAL, including states created with the
removed patch. Any future AA1 work needs independent path-specific validation.

Draw Distance Enhancements is shown below Graphics Enhancements while the
parent is enabled. It defaults to OFF. For verified Japan/US executables,
ON extends car disappearance distance from 8 to 16 and adds up to sixteen
course sections. With it OFF, both retain their native disappearance range.
The existing four-times car-detail thresholds require only Force Texture LOD0,
independently of Graphics Enhancements, in Japan, US and PAL. Native detail thresholds are otherwise used,
including when only draw distance is enabled. The native-detail fallback for
limited display-list space is retained. PAL uses its verified native selector
and seven matching detail rows; its draw distance remains unchanged. All these patch choices require a
content restart. Composition runs while building the existing patch list;
there are no extra draw/vertex callbacks, buffers, copies or rendering passes.

The full intro opaque-body and hair paths are still being audited. An
AA1 bit in a builder is insufficient proof that every character draw uses
it. Captured menu passes also use FBA and source alpha below 128, which
affect the native coverage rules. These states must be retained when
adding GSdx AA1; no general alpha or opacity replacement is applied.

PAL 60fps uses a 1/60 race/replay step and a 5/6 scheduler for the original
50-Hz rules, timers, input and replay storage. Menus retain their original
cadence. Its shorter frame budget requires an EE clock floor of 130%; a
higher user-selected clock is retained, and disabling the option removes
the floor. Native race checks at both outputs and both display levels
advance 50 game-time ticks and deliver 48,000 audio frames over 60
displayed frames.

## Memory configuration

The current enhanced-output captures and texture-remap validation use
`System Memory > 128MB + 8MB IOP (TOOL)`. This exposes 128 MiB of EE RAM and
8 MiB of IOP RAM instead of the retail 32 MiB / 2 MiB layout. It is an
explicit, restart-only system-memory setting: Ridge Racer V's enhancement
options do not automatically select TOOL or make the game use all of the
extra EE/IOP memory.

With a verified progressive display profile (`AUTO` or `AUTO (MAX)` plus
Progressive (VESA/Cable)), the core also uses **8 MiB
of GS EDRAM backing in total**, rather than the native 4 MiB. Expanded
colour/depth views use the private upper bank and the wrapped-depth
handling described above; native GS addresses and the guest-visible
register layout are retained. This is separate from the TOOL EE/IOP memory
setting. The 8 MiB describes the emulated GS address space, not total host
GPU memory usage.

`Force Texture LOD0 (Restart)` and Code Optimizations can be used with this
TOOL/progressive configuration. Neither option, by itself, enables the
expanded GS backing or changes EE/IOP RAM size. Restart after changing
these restart-only options or System Memory. States captured with TOOL and
the expanded progressive GS layout require matching memory and display
settings; they are not interchangeable with retail-memory/native-output
states.

## States and generated code

State-extension version 4 records width, enhancement level and executable
CRC alongside the existing Tekken display-mode tag. Both earlier version-3
formats remain readable, distinguished by their payload lengths.
Incompatible layouts are rejected before changing emulator state.
Legacy/native states require OFF; switching width, depth layout or region
requires a matching state or a fresh boot. Queued guest registers and
vertices remain in their native representation so state replay and
runahead do not apply the transform twice.

`display_boot/build.py`, `pal_fps/build.py` and `mirror/build.py` generate
the checked-in headers. The first two need little-endian MIPS binutils;
the last needs the GLSL/SPIR-V tools. Their `--check` mode verifies that
the committed headers match their sources. No disc content is included.

`tests/patchmanager` checks region recognition, native and derived address
layouts, emitted PAL scheduling code, AA1 tag bits and UI sampling bounds.
It also checks every full-height overlay page in both banks, normalized
texture descriptors, executable guards and complete validation before
resumed overlay code is written.
`tests/rr5mirror` executes the colour/depth mirror kernel and Cable spill
transfers on Vulkan and checks all eight MiB, including untouched bytes.
`tests/stateext` covers layout compatibility and older state extensions.

With Display Enhancements, GSdx renders RRV's narrow, untextured texture-data
sprite runs through the native CPU rasterizer. This preserves the car's door
number instead of repeatedly rebuilding it through a scaled render target.
Only opaque, depth-free PSMCT32 writes with a 64-pixel stride and a bounded
clipped footprint wholly inside the lower four MiB qualify; expanded-bank and wrapping draws retain the GPU
path. `tests/gslowbanksprites` checks the lower-bank boundary and rejected
rendering features. The existing software rasterizer performs the writes and
texture-cache invalidation; guest vertices and savestate layouts are unchanged.
The fast path uses the x86 software vertex conversion; ARM64 retains its GPU path.

## Fast I/O

Auto completes ordinary R5.ALL reads into aligned EE or IOP RAM in the archive
loader call. It uses the mounted image and the game's own sector index.
The default is Auto. OFF restores both original calls. Fast CD/DVD Access
is independent. Restart content after changing Fast I/O and match this
setting for save states, replay, netplay and run-ahead.

Auto also removes the shared Now Loading animation and runs up to 64
loading steps between display waits. The game still checks for completion
and submits its screen clears, so a short black transition can remain.
The normal frame wait resumes as soon as the loading draw stops.

The direct path requires a mapped image. Physical discs, chunked readers,
and streaming use the original path. Changing media invalidates
the mapping until the loader is configured again. No expansion RAM is needed.
