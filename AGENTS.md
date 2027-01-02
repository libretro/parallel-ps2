# AGENTS.md

Instructions for anyone, human or agent, changing this core. Read the
section that covers the code you touch before touching it.

## Ground rules

- **C89 for new code.** New code is C89 that MSVC compiles: `/* */`
  comments, declarations at the top of a block, no C99 or C11 in a C
  unit. C++ that new code plugs into is rewritten as C89 with it, and
  the C++ in the core is going away: `tests/cxxshrink` lists what is
  left, fails on a new C++ source and makes a conversion drop its line.
  A header a C unit reaches compiles as C89 and as C++
  (`tests/cheaders`); C and C++ units agree on each other's symbols
  (`tests/clinkage`).
- **No locks.** Threads hand work over through atomics, SPSC rings and
  eventcount park/wake. A mutex added to fix a race is the wrong fix:
  give the state one owner (see Ownership).
- **Stack frames.** At most 4 KiB in the core's own code and 2 KiB in
  libretro-common (`tests/stackframe`).
- **libretro-common is a copy.** Files under
  `libretro/libretro-common/` stay plain syncs of RetroArch's
  `libretro-common/`, changed in RetroArch first: see
  "libretro-common: RetroArch first".
- **Every fix ships with its test.** A suite is a directory under
  `tests/` with a `build.sh`; `tests/run-all.sh` finds it, CI runs it.
  The test fails on the broken code and passes on the fix. A flaky test
  is fixed, not rerun; a slow one is made faster.
- **Build it everywhere it ships.** Touched units compile with MinGW and
  in an Apple shape as well as on Linux. A commit that adds or removes a
  source builds the Makefile and CMake to completion.
- **Optional features are neutral when off.** A setting off costs
  nothing over the code without it.
- **Never compile a pipeline on the draw path.** After boot, nothing on
  the GS thread, the EE thread or inside `retro_run` creates a shader,
  a pipeline, a library or a GL program, or waits for one to be
  created. This outranks every other renderer change: a commit may
  move a compile off the draw path, and none may add one, not even for
  a state seen once. The draw paths that still compile are listed in
  "Shader compilation and stutter"; removing them comes first.
- **No allocation mid-game.** After boot, nothing on the EE, IOP, GS,
  VU or render threads or inside `retro_run` allocates or frees memory:
  no `malloc`, `new` or `realloc`, no container that grows or rehashes,
  no temporary string or vector, and no driver object (buffer, image,
  view, descriptor pool, command pool) made for one draw, pass or frame.
  Storage is sized when the core starts, content loads or a setting
  changes, from the most that can be live at once ("Reuse storage with
  a defensible bound"), and reused; a pool that runs out takes its
  defined exhausted path, not a bigger allocation. Like a compile on
  the draw path, an allocation found on a play path is a bug: a commit
  may move one out of play, and none may add one. The sources already
  clear of them are listed in tests/noalloc, which fails on a new one:
  a source cleared joins the list.

## Speed of light

Measure against what the work needs and what the hardware can do, not
against the previous build. Every byte copied, allocation made, layer
crossed and wait taken is a cost with a reason or a defect.

- **The cost model** is bytes moved, cache lines touched, instructions,
  allocations, driver calls and waits, together with the guest progress
  they bought. A copy removed on one thread and added on another, or on
  the GPU, is not removed.
- **Ownership, representation and granularity before instructions.**
  Fewer shared writers, fewer temporary forms of the same data and fewer
  redundant driver interactions first; instruction tuning last.
- **Delete by reachability.** Code nothing reaches costs
  initialisation, binary size and maintenance. Trace the configurations,
  callbacks and failure paths that could reach it, then delete it.
- **Inspect what the compiler made** where it can undo an optimisation
  (a `malloc` plus `memset` becoming `calloc`, a hidden TLS call, a
  copy loop turned back into `memcpy`).
- **Acceptance.** Exact output and preserved lifetimes first. Then the
  measured benefit. A smaller copy count, a C rewrite or a
  microbenchmark win alone does not show smoother play.
- **Stop conditions.** Keep the copy if the consumer outlives the
  borrow. Keep the barrier if its proof is missing. Keep the general
  shader if the equivalence is incomplete. Keep the fallback when the
  new method loses.

## Zero-copy and borrowed lends

Every change looks for copies to remove in the code it touches, and
every delivery says what it found and removed. A copy that stays has a
reason a reader can see.

- **One owner, the rest borrow.** Data is owned once. Everything else
  takes a pointer and a length for a bounded time. The borrow ends
  before the owner frees or reuses the memory, and a borrowed slice
  outlives every consumer, including the driver call it is passed to
  and the GPU submission that reads it.
- **The borrow contract.** Acquire a valid view and its reference;
  settle its producer; consume it within its lifetime; release it after
  the last synchronous read or the fence of the last asynchronous one.
  A consumer that stores the pointer, or a guest that may write the
  memory meanwhile, needs a snapshot or a proven copy-on-write. A
  pointer alone is not a zero-copy design: a lease, a pinned slot, a
  generation-tagged handle or a submission index makes the lifetime
  explicit.
- **Producers write where the data ends up.** A decoder writes into the
  memory the backend lends for the upload (`GSTexture::Map`), a stream
  into its stream buffer (`VKStreamBuffer`, `GLStreamBuffer`), a CDVD
  reader straight from the mapped disc image, a paraLLEl-GS host
  transfer's packets into the upload ring its copies read (rooms back
  by submission value; without room, the payload vector as before). No
  intermediate buffer,
  no container returned by value to be copied somewhere else, no
  pop-to-scratch stage.
- **No slurps.** Files are mapped, or read in place through
  libretro-common's filestream/VFS (`vfs_hybrid`). A file read whole
  into a fresh allocation, to be parsed or compared, is a bug when it
  could be mapped or streamed. A parser borrows the mapped bytes for as
  long as its tree lives.
- **Copies that must stay say why.** Some copies are what keeps the
  emulation correct, and stay, with a comment naming the reason:
  - guest memory the GPU reads later is snapshotted when the GS thread
    takes it, as the EE and IOP go on writing it (a texture, a CLUT, a
    vertex buffer, a packet). A bounded snapshot reused while unchanged
    is often faster than fencing every guest write: make it small, do
    not make it go away;
  - data a driver or an API hands over only for the length of a call;
  - a buffer that keeps a failed or cancelled read from changing its
    destination.
- **Say exactly what "zero-copy" removed.** No CPU pixel copy, no
  CPU/GPU round trip, a borrowed GPU image and shared memory are
  different claims. Name the duplicate that went and the work that
  stays (the GPU may still copy, the driver may still stage).
- **Write the final representation once.** Byte swapping, format
  conversion, decompression and guest-visible snapshots are work the
  emulation needs: fuse them into the write to the final destination
  rather than adding a stage.
- **Reuse storage with a defensible bound.** Capacity comes from the
  most that can be live at once, the guest's address space or bounded
  in-flight work, never from a number chosen to hide an allocation.
  Reset counts rather than clear payloads, do not clear bytes about to
  be overwritten, and define what happens when the pool is exhausted.
  A pool that grows on exhaustion still allocates.
- **Three ledgers for a resource.** Content (which producer wrote the
  newest version, covering which bytes), lifetime (which owner, command
  buffer, submission or frontend ticket can still reach it) and cost
  (bytes, passes, driver calls, allocations, waits). Draw the graph of
  an expensive transition, remove the edges whose consumer can use an
  existing version, and only then schedule what remains better.
- **Validate first, mutate second.** Reject bad offsets, counts and
  overflowing ranges before touching a destination. An empty span is
  zero bytes, never one, and never a pointer formed past the end.
- **Measure it.** Bytes copied and allocations made are work results:
  count them where they happen, and say what changed. They are not
  frame-time results until timing shows it.

## Ownership and threads

- **Change ownership, not the lock.** One thread owns a structure's
  mutation; others send it requests and read immutable publications.
  SPSC where there is one producer and one consumer, MPSC where there
  really are several.
- **Publication is a lifetime contract.** Fill every field, then
  release-publish; acquire before reading. A job published to a worker
  is self-contained: never a pointer to a stack temporary, never moved
  after its interior pointers are set. Completion is the last access to
  a request: the caller may reuse its storage at once.
- **Parking has two checks.** Check the predicate, prepare the
  eventcount wait, check again, then commit or cancel. A one-check sleep
  loses wakeups. Parking an idle worker is fine; busy-spinning one is
  not.
- **Name progress precisely.** An atomic fast path is not lock-freedom.
  A CAS loop waiting for an owner-held bit is a lock. Finite polling
  before parking is a latency policy.
- **Shutdown and failure paths are part of the design.** Stop the
  producers, cancel queued work, finish active work, drain the results,
  release the references, and only then destroy device objects. Join
  workers even when the feature they serve was off.
- **The frontend owns pacing.** One frame per `retro_run`
  (`tests/framepace`), the input of a run in its picture
  (`tests/latency`). No wall clock decides emulated progress, and a
  faster `retro_run` that advances less of the machine is not faster.
- **On the frontend's link a `retro_run` is a span of emulated time**
  (`pcsx2/FireWire/fw_bus.h`), not a vsync, and only then: the frontend
  offers the interface to consoles it runs together, and without it
  nothing of the pacing changes. Only `retro_run`'s thread calls the
  interface. The EE hands its advances over and parks, stops itself at
  the span's end, and never runs past its grant but to finish a block.
  What goes over the cable is a protocol other cores speak (RetroArch's
  `libretro-common/link/PROTOCOLS.md`): other payloads need another id.
  `tests/ilink` runs whole consoles in RetroArch's link harness.

## Allocations during play

`tests/vknegotiate` counts what the core allocates during play (glibc on
Linux, no sanitizer): its frontend takes the core's `malloc`, `calloc`,
`realloc` and aligned allocations (`operator new` comes through them),
names each by the core's three innermost frames and its thread, and
leaves out what the driver allocates while the core records into it.
Every thread counts, the build-ahead ones too: they run beside play, so
an allocation of theirs lands in the count or not as they are scheduled,
and the rule holds for them as for the frame's threads. They make their
storage when they start (the Vulkan warm-up thread, `VK-Warm`, must
allocate nothing during play), and a thread a core makes is named
(`sthread_setname`) so its sites say whose they are. Nine cases on the
Vulkan, paraLLEl-GS and software renderers each have a ceiling there,
none above nothing now: a commit may lower one and no commit may raise
one. To see where a case
allocates, run it with `VN_COUNT_ALLOCS=1` and resolve the sites with
`addr2line -f -C -e <core> <offset>`.

What is left, the counted cases past their room, every one a bug:

- paraLLEl-GS: a frame's descriptor sets past its first pool of each
  layout (`DescriptorSetAllocator`: thread index 0's made with the
  layout, the other threads' as first used), buffer blocks past those
  kept, a flush's textures and copies past `MaxTextures` and the copies
  it flushes at, and a bindless pool past the four made at init while
  the GPU holds the others. A page's lists of the textures read from it and the
  recycled image buckets have room made at init and never grow: a full
  list of cached textures gives up its oldest, a pass's short-term one
  past its room leaves the page to forget them all when written
  (`tests/vknegotiate`, `LRPS2_TEST_PGS_PAGE_TEXTURES`), a full bucket
  gives up its oldest image. The images and views those and a pass's
  textures hold come from Granite's pools reserved at init
  (`Device::reserve_image_handles`; past that room they allocate), and a
  readback read in parts is held in room made at init. Pipelines built
  ahead go into room each program reserves before the builders start
  (`Program::reserve_pipelines`); command buffers, the frames' deferred
  lists, the state vectors and the flush's block list are sized when
  they are made.
- The software renderer's generated code allocates nothing (its maps
  are sized when it starts); a function a draw first needs is still
  generated then, a compile on the draw path (see below).
- The software renderer's texture cache past the room made with it: a
  texture's object past 512, its pixels past a 64 MiB block
  (`gs_sw_texture_cache_lookup`, `gs_sw_texture_update`).
- The software renderer's vertex heap, past its two buffers made for
  the largest draw: when both are still held by queued draws.
- The software renderer's display read past the 4 MiB made at start:
  only one at 2x in a format the 2x memory does not hold (a native one
  is read into the texture's upload, or a block row at a time).
- Local memory's page-to-tile maps (`gs_page2tile_map_get`) past their
  room: more than 1024 held at once, or tables past an 8 MiB block. The
  textures holding one count it; those none holds go when room is
  needed.
- Texture objects past the pools made with the device
  (`gs_texture_object_take`: 4096 textures and 256 download textures
  live at once, every renderer).


The target is the console's own behaviour: a game never waits for a
shader. Starting a game for the first time, with no shader cache and no
pipeline list, plays the same as a run with full ones. Nobody should be
able to see a shader stutter or a pause. Shader compilation gets better
with every commit, and never worse.

PSO here means a complete pipeline (`VkPipeline`, a D3D12 PSO, a linked
GL program). SPIR-V words, a shader module, a driver cache blob and a
ready pipeline are different things: a warmed shader alone does not make
a first draw free of a hitch.

Where the renderers stand: Vulkan builds the utility pipelines and the
listed TFX pipelines on a warm-up thread, and draws a key it has not
built with a dynamic sibling while its own pipeline is built ahead;
D3D12 builds its shaders as the device is created and draws a pipeline
not ready with a dynamic sibling while its warm-up thread
(`GSD3D12Warm`) builds its own; paraLLEl-GS builds its pipelines ahead
on its own threads and draws a shading variant not built yet with its
dynamic ubershader. The rule is
not met yet. These draw paths still compile, and each one is a bug to
remove, most-played first:

- Vulkan without graphics pipeline libraries (or without depth/stencil
  state on the command buffer, whose pixel shader parts the cover cannot
  hold): `vkd_get_tfx_pipeline_missed` (GSDeviceVK.c) builds a key of a state no
  pipeline list held whole (`vkd_build_tfx_pipeline`) and lists it; with no
  warm-up thread every key is built so. The utility pipelines and a
  sibling for every listed state (with libraries, the pixel shader parts
  it links from) are built before the device is handed over, so a listed
  key the thread has not got to draws with its sibling: `tests/vkpipewarm`
  holds a run with the list and no time between loading and the first
  frame to none built on the render thread, with the libraries and
  without the dynamic depth/stencil state too. A sibling that does the
  key's blend in its shader (one for every blend of a state) was tried
  and left out: no driver tested blends as a shader can bit for bit
  (lavapipe differs by one on most blends), and a sibling a bit off
  makes a frame depend on timing (readback, savestates, netplay). With
  the libraries, the warm-up thread builds every shader part a sibling
  links from
  (`TFXLibraryCover`) before the device is handed over, and the listed
  keys' output parts, then the likeliest blends' (`vkd_tfx_output_seed`);
  the draw path links, and makes an output part (no shader) only for a
  blend neither had; `tests/vkpipewarm` holds a run from nothing to none
  built on the render thread, and one with the list to no output part
  made there. A miss is never drawn with another blend, skipped, or
  waited for: the pixel the key's own pipeline draws is the only one.
  The draw tables are sized as the device is made (the list's keys and
  4096 more, the cover's and the seed's parts) and never grow: past
  that, a new key takes an evicted entry's place (`vk_pipe_slot`), its
  pipeline destroyed with its command buffer, and a key evicted that is
  drawn again is a miss again. `tests/vkdevice` holds tables made small
  to none grown and nothing used after it was let go of.
- D3D12: no shader is compiled on the draw path. Every vertex shader and
  the dynamic pixel shaders (D3D11's, the key in root constants) are
  built as the device is created; a draw whose pipeline is not ready
  queues it for the warm-up thread and draws with its dynamic sibling,
  and the first frame waits for the utility pipelines and the listed
  siblings. A PSO bakes blend, depth, stencil, colour mask, topology and
  formats, so a sibling for state no earlier session drew is still
  created on the draw path (`CreateTFXSibling`: the driver's part, no
  HLSL), and listed for the next start; it goes when that state is done
  in the shader. Without threads every miss builds its own pipeline
  there (`AddMissingTFXPipeline`). `tests/d3dswdraw` holds every case to
  no shader compiled and no pipeline but a sibling built on the render
  thread, none at all drawn again with the list, and to D3D12's picture
  drawn with siblings alone.
- D3D11 without threads, or on a device the frontend made
  single-threaded: without the worker a pixel selector not built yet is
  compiled on the draw path, and on a single-threaded device the
  worker's shader is made into an object there. Otherwise every vertex
  shader and the dynamic pixel shaders are built as the device is
  created, a new pixel selector draws with its dynamic shader while the
  worker builds its own, and `tests/d3dswdraw` holds every case to none
  built on the render thread.
- OpenGL: none on the draw path. The dynamic programs (by flat colour,
  vertex expansion and destination alpha test class) are built as the
  device is created; a new selector draws with one while the driver's
  threads compile its own (`KHR_parallel_shader_compile`), and without
  those threads it stays drawn with one. `tests/glnegotiate` holds every
  case to none built on the render thread and to the Vulkan picture with
  programs of their own and with dynamic ones alone.
- deko3d (Switch, Switch 2): none, ever: the consoles have no compiler.
  Every program is in the core, compiled ahead by devkitPro's uam and by
  uam2 (`tools/deko3d/gen_deko3d_shaders.sh`), the TFX ones the OpenGL
  renderer's dynamic programs in the classes of `GSDekoPrograms.h`, and
  pipelines are not a thing deko3d has. After a change to OpenGL's GLSL
  (`pcsx2/GS/Renderers/OpenGL/*.glsl`) or to the key (`GSDynamicKey.h`), run the script again
  for both consoles: `tests/dkprograms` fails until it is, and holds
  every selector to a program that draws it. `tests/dkrender` draws with
  the same GLSL on a stand-in deko3d (`tests/dkgl`) that holds the
  renderer to deko3d's rules, and to the OpenGL picture; no suite runs
  on a console.
- Metal (macOS, iOS, tvOS): none at a draw. There is no Metal source in
  the tree and nothing is compiled from source at run time: every
  function is in the core as AIR, made from OpenGL's GLSL by
  `tools/metal/gen_metal_shaders.sh` (no Mac needed) and packed into one
  Metal library (`shaders/metal_bank.inc`, about 230 KB for each kind of
  system). The TFX ones are the dynamic programs again, in the classes of
  `GSMetalPrograms.h`. A pipeline state is still compiled from a function
  and a blend, so the device makes the cover (`gs_mtl_cover`,
  `GSMetalPipelineKey.h`) on worker threads before it is handed over: the
  functions that take any selector with every blend, mask and format a
  draw can ask for. A draw whose own class has no pipeline yet draws with
  the cover's, the same picture, while the workers make it. A blend, a
  target format or a pass new to the renderer has to be in the cover:
  `tests/gshwblend` fails on a blend that is not, `tests/mtlprograms` on
  a selector with no function that draws it and on a bank of other GLSL
  than the tree's: run the script after a change to OpenGL's GLSL or the
  key.
- paraLLEl-GS: none on the frame's threads for what `tests/pgspipelines`
  draws. Built on the compile threads before the device is handed over:
  the passes every frame dispatches (binning, triangle setup, the qword
  clears, the single-sample heuristic, CLUT writes, texture analysis,
  EXTWRITE), the uploads and VRAM copies by format and direction (a
  copy's first pass and a host transfer keyed on the destination's
  format alone), a local copy to each format with its source format read
  from the copy's descriptor and the pairs the last session's list
  holds, the plain shading variants at each sampling rate, and the
  dynamic ubershader (`ubershader_dynamic.inc`: `ubershader.comp` with
  `DYNAMIC_VARIANT`, its formats and variant flags pushed rather than
  specialised; `tests/pgsdynamic` holds the file to its source). A
  shading dispatch whose own variant is not built draws with the dynamic
  one, and a local copy between two formats whose pair is not built with
  the descriptor's source format, while the variant builder
  (`PGS-Variant`) builds it. Each pass sets every piece of state its
  pipeline is keyed on (subgroup size, specialization constants, an
  upload's CLUT format as only 16-bit or not), so what is built ahead is
  what it binds.
  A sampling rate changes while a game runs: with the option, with a
  frontend's upscaler and with the video mode it follows. It is never
  waited for: `pgs_renderer_prepare_sampling_rate` says whether the
  rate's pipelines are there and has them built if they are not, and
  the frames go on at the rate they have until they are. With an
  upscaler the rates it may ask for are built from the start.
  `tests/pgsupscaler` holds both changes, from no cache, to none built
  on the frame's threads.
  On D3D12 (`parallel-gs/d3d12/pgs_vk_d3d12.c`, which answers the Vulkan
  calls the renderer and Granite make with the frontend's device) the
  same threads build the same lists, of the DXIL bank's shaders
  (`gs/shaders/pgs_dxil_modules.c`, made from the SPIR-V by
  `tests/pgs/dxilbank.sh`: run it again whenever a shader or a variant
  table changes). The shading variants, plain or not, are made from the
  dynamic ubershader's templates (`pgs_dxil_templates.inc`, `dxilbank.sh
  --templates`), whose buffer reads say how their data is aligned; the
  bank has none of them. `tests/pgsd3d12` holds D3D12's
  pictures to Vulkan's.
  A display circuit in PSGPU24 (PS1 mode's movie format) is drawn by
  `shaders/sample_circuit_gpu24.frag`: one module with no specialization
  constants, so one pipeline at any scale, built with the scanout's.
  Its DXIL is `pgs_dxil_gpu24.inc`, not in the bank: after a change to
  that shader, rebuild it into the SPIR-V bank (`shaderbank_build.sh
  build sample_circuit_gpu24`), then run `tests/pgs/dxilbank.sh --gpu24`.
  On Metal (`parallel-gs/metal/pgs_vk_metal.c`, below) likewise, each
  pipeline's AIR made from the SPIR-V on those same threads.
- paraLLEl-GS uploads of a texture used for one pass only the blocks
  that are sampled (`shaders/sampler_feedback.comp`), with buffer device
  addresses or, on D3D12 and Metal, offsets. After a change to that shader, run
  `shaders/sampler_feedback_nobda.sh`, then `tests/pgs/dxilbank.sh
  --analysis` (its DXIL is `pgs_dxil_analysis.inc`, not in the bank);
  `tests/pgsanalysis` holds both to the same work.
- paraLLEl-GS feeds a frontend's temporal upscaler (DLSS, FSR, XeSS)
  on both: `parallel-gs/gs/pgs_upscaler.c` keeps and matches what is
  drawn and gives the jitter, `pgs_renderer_upscaler.c` draws the motion,
  depth and translucency images, `PGSFrontendUpscaler.c` talks to the
  frontend. It is a draw handler of its own in front of the others, so a
  session without an upscaler runs none of it. After a change to
  `shaders/upscaler_*`, run `shaders/upscaler_motion.sh`, then
  `tests/pgs/dxilbank.sh`; `tests/pgsupscaler` and `tests/pgsd3d12` check
  what the frontend is told.
- The software renderer (and the hardware renderers' sprites it draws):
  the setup and scanline functions of the keys a session drew with are
  kept in the cache folder (`sw_draw_keys_<tier>.bin`, the build's and
  the tier's alone) and generated before the next one's first frame
  (`GSDrawScanline.c`); a key no session drew is generated as a draw
  first needs it (about 8 microseconds). `tests/vknegotiate` holds a
  case run again to none generated as drawn and the same picture.

The way out is the same everywhere: a small covering set built before
the first frame, so that every key has a correct pipeline ready, and
the specialised pipelines built by workers. On Vulkan that is a pixel
shader library whose key holds only what shapes the module's interface,
vertex libraries by topology and vertex selector, both by render pass
compatibility class, and a sibling fast-linked (no link-time
optimisation) from them. Fast-linking libraries that were all built
ahead, and creating a library with no shader in it, are the only
pipeline calls the draw path may make. The cover is built while the
game boots (device creation waits for it): boot may take longer the
first time, play may not.

### Invariants

1. **Nothing new compiles on the draw path.** After boot, no shader,
   pipeline or program is created on the GS thread, the EE thread or
   inside `retro_run`, and nothing there waits for a compile. A code
   path that adds one is a bug, even when it only runs the first time a
   state is seen. Moving an existing one off the draw path is the
   direction of every change here.
2. **Every draw has a correct pipeline ready.** A draw with no
   specialised pipeline yet uses one that renders the same result: the
   dynamic sibling, with what was baked supplied through push constants,
   uniforms or dynamic state. Never a skipped draw, a placeholder or a
   guessed approximation. Before a key loses a field to dynamic state,
   show that the dynamic version renders the same.
3. **A miss is a state machine.** Unseen, queued, words ready, pipeline
   queued, pipeline landed. The draw takes the best ready step: the
   specialised pipeline, else a ready sibling while the specialisation is
   queued. There is no synchronous step: a renderer that still builds
   on a miss carries a listed violation, counted as such and gated so
   the count only falls. Count each step.
4. **Workers never hold up a draw.** Compile queues are bounded, and
   admission counts results not yet drained as well as work not yet
   done. A full queue defers speculative work and the draw goes ahead
   with its ready pipeline. Finished work is adopted on the thread that
   owns the cache; a worker result that lost the race to a draw-path
   build is destroyed, not swapped in. Raising queue sizes or worker
   counts because utilisation looks low is not a fix.
5. **The cache is never what removes a stutter.** Invariants 1 and 2
   hold with "Disable Shader Cache" on and with no pipeline list. With
   the cache on:
   - nothing reads or writes the disk on the GS or EE thread, or in
     `retro_run`;
   - recorded keys, shader binaries and driver pipeline data collect in
     memory and are written by a worker at shutdown or on pause;
   - cache files live in the frontend's system directory;
   - a rejected or mismatched driver blob is a recoverable miss: start
     from an empty cache.
6. **Cache the right representation.** The pipeline list holds keys,
   independent of the driver, and survives a driver update; a driver
   pipeline cache or a GL program binary is tied to its build, vendor
   and version and is never reused across devices on the strength of a
   portable key. A list written at the end of a short session merges
   with the old one rather than replacing it.
7. **Zero-copy in the shader path.** Each shader's words are owned once
   and handed over without a copy.
   - The Vulkan shaders are SPIR-V built into the core
     (`VKShaders.inc`); a draw's interface is settled in those words
     (`VKSpirvPatch`), and no compiler runs at run time. Keep it so.
   - Cache files are mapped, or read in place through filestream/VFS;
     validated slices go straight to the driver (`vkCreatePipelineCache`
     initial data, program binaries) and are unmapped after the call
     that consumed them.
   - No slurps, no byte-by-byte copies, no wrapper allocated only to be
     discarded. Shader text and IR are built in fixed or reused storage,
     with no formatted temporaries and no heap allocation during play.
8. **Stable identity.** Keys are compared byte for byte:
   - zero the padding before hashing;
   - zero the fields a shader does not read (`VKPipelineKey.h`), and
     audit every field through key construction, pipeline creation and
     dynamic-state emission before removing one: omitting state a
     pipeline consumes is a rendering bug;
   - include the backend, the target (SPIR-V version, shader model, GLSL
     dialect), the render pass and the host configuration;
   - never key on a pointer, an address or a module handle.
   Changing what a key means, even when its size stays the same, bumps
   the list and cache version in the same commit. Version by meaning,
   not by byte count. A corrupt or mismatched file is a recoverable
   miss.

### Draw-side overhead

- **Compare in the destination.** Uniform and constant blocks compare
  and update in their packed form; no second copy of the values exists
  to compare against.
- **Reuse immutable snapshots.** An unchanged constant block reuses its
  staged copy within the same staging generation; a reset, a load, a
  rotation or a reallocation invalidates it. Never overwrite a snapshot
  an in-flight draw can read.
- **Descriptors.** Reuse a set when its contents are unchanged and move
  dynamic offsets; write a fresh set when anything changed. A set an
  in-flight command buffer recorded is never patched in place.
- **Clear and draw are separate states.** A clear never reuses a draw
  pipeline or inherits its dynamic state, nor the other way round.
- **Granite carries only what paraLLEl-GS uses.** No profiling,
  timestamp, breadcrumb or debug-channel layer, no WSI, and no device
  extension the core never touches: everything Granite enables lands on
  the frontend's device. Paths behind context flags the core never
  passes (descriptor buffers and heaps, video queues, pipeline binaries,
  presentation extensions) and features nothing asks for (mesh and task
  stages, YCbCr conversions, events, surface prerotation, render passes
  past one subpass of colour attachments) are deleted, not kept dormant. `tests/vknegotiate` fails on any extension in its
  unwanted list; drop vendored Granite code rather than gate it. Where
  libretro-common or the core already has a piece (aligned allocation,
  logging, thread names, time, the Vulkan loader and its entry point
  list, device memory through GSVulkanHeap.c), Granite uses that rather
  than its own copy; `tests/pgslog` fails if a replaced or deleted one
  comes back.

### Regressions to guard

Eviction or worker landing never leaves a draw bound to a recycled
entry. A device or renderer change quiesces the workers before the
words, modules, libraries, pipeline cache and device are released. A
savestate load or reset invalidates staging generations and binding
state. Geometry-shader and every pipeline-library variant are tested,
not only vertex and fragment.

### The gate: every commit, measured

Any commit that touches `pcsx2/GS/Renderers`, the shaders, the pipeline
keys, the warm-up threads, or the cache and file I/O behind them runs,
before delivery, `tests/vkpipekey`, `tests/vkspirv`, `tests/vkpipewarm`,
`tests/d3d12warm`, `tests/pgspipelines` and `tests/swdraw` as well as
`tests/run-all.sh`, and reports the renderer's pipeline counters (built
on the render thread, built ahead, handed over, drawn with a sibling)
for:

1. cold: no cache and no pipeline list;
2. the pipeline list only;
3. everything warm;
4. a savestate loaded into a fresh process.

Report the results in the delivery summary, not in the commit message.

- **Hard gates.** These don't depend on the machine, so they must not
  get worse: pipelines built on the render thread after boot; draws
  waiting for a compile; distinct pipelines and shaders built for the
  same cases; heap allocations during play attributed to the renderer;
  pictures identical to the reference, with no validation errors.
- **Timed gates.** Compared with the parent commit on the same machine:
  boot to first frame, warm-up time, worker pipeline creation time, and
  `retro_run` p50/p99/max with the count of runs over the frame budget.
  A regression beyond the run-to-run spread blocks the commit.
- **Cold must match warm.** The cold run's p99 and max `retro_run` stay
  within the warm run's spread. A gap is a stutter to fix.
- **Synthetic cases only.** Test cases are generated or synthetic
  (`tests/swdraw`'s packets, synthetic BIOS images). No game names and
  no disc images, in files, comments or messages.

### Measuring honestly

- **Clean runs.** Time on an idle machine, with nothing else building,
  and alternate parent and candidate (ABBA). Timing runs take no
  screenshots, picture hashes, readbacks or GPU query polling; picture
  checks are separate runs. Report medians, p99 and max with frame
  numbers, never a single run, and never a best of several.
- **Record the controls.** Revisions, driver, GPU, OS, renderer, the
  extensions actually enabled (dynamic state, pipeline libraries),
  compiler flags, affinity, warm-up and timer resolution go with every
  result. Keep caches and lists of private copies; never empty the
  frontend's system directory to make a cold run.
- **Explain hitches with counters.** Don't diagnose a hitch by how it
  looks. A long frame is a compile only when the compile counters put
  one at that frame; readbacks, guest CPU work and I/O look the same.
  Time driver calls with CPU time, completed GPU work with retired
  timestamps.
- **Counters cost nothing in release builds.** They exist only in the
  profiler build (`make PROFILER=1`). Each is one atomic add where the
  event happens. No logging on paced paths, no wall clocks, no extra
  work. Cycle counts use `cpu_features_get_perf_counter()`.
- **Equal fixtures.** Instrument both sides the same way and read the
  generated code before believing a small difference. Use a monotonic
  high-resolution clock.
- **Count useful work.** Count new pictures and emulated progress too.
  A run that repeats frames or skips guest work only looks faster.
- **Keep work and time apart.** Fewer compiles, fewer bytes copied and
  fewer allocations are work results. They are not frame-time results
  until timing shows it, and a mixed timing result stays mixed.

## The Metal renderer

`pcsx2/GS/Renderers/Metal`, built by default for `osx`, `ios-arm64` and
`tvos-arm64` (`HAVE_METAL`, CMake's `USE_METAL`), offered as "Metal" and
taken on Auto where the frontend prefers a Metal context.

- C89 only, Objective-C's too: messages go through `GSMetalObjC.h`. No
  `.m`, no Metal source, no framework linked (the frontend has them), only
  the Objective-C runtime.
- It draws on the frontend's device and queue (`libretro_metal.h`) and
  hands over its own texture, no copy; what was committed before
  `video_refresh` is all the frontend needs. The texture handed over is
  not drawn into again while it is the one on show.
- How a draw reads its target is settled once, as the device is made: from
  the colour attachment on a GPU that can (Apple's, a tile GPU: nothing
  leaves the tile), tried with a few pixels first; from the target itself
  behind a `textureBarrier`; or from a copy. A function that reads the
  attachment has no second colour, so its blends are done in the shader
  (`gs_mtl_blend_in_shader`) and its hardware ones never name one.
- Load and store actions are part of the picture and of the cost: depth
  is stored, stencil only for a destination alpha test, and a pass begins only when its targets
  change. Do not end one to upload, clear or copy what the next draw does
  not read.
- CPU memory the GPU reads is a ring (`GSMetalStream.h`), given back when
  the command buffer that read it says it is completed, which is asked and
  never waited for. The waits there are: a readback the game asks for, a
  ring with every byte in flight, and the device's end.
- Metal has no 24-bit depth on Apple's GPUs (`Depth32Float_Stencil8` it
  is), no geometry shader (the vertex function expands), no triangle fan,
  no choice of provoking vertex (the renderer puts the colour where
  Metal takes it) and no primitive ID that old systems have.
- `tests/mtlrender` draws on a stand-in for Metal (`tests/mtlsim`) that
  runs the AIR in the core and fails on a broken rule of the API; the
  pictures are OpenGL's. It shows nothing of Apple's compiler or GPUs:
  `.github/workflows/metal.yml` runs the same on a Mac. AIR is not a
  documented format: a form `gen_air.py` has not made before is unproven
  until that job has drawn with it.
- It is not paraLLEl-GS's: that has its own way onto Metal (below), and
  falls back on this renderer where the GPU is an older one.

## paraLLEl-GS on Metal

`pcsx2/GS/parallel-gs/metal`: `pgs_vk_metal.c` answers the Vulkan calls the
renderer and Granite make with the frontend's Metal device, as
`d3d12/pgs_vk_d3d12.c` does with a D3D12 one, and `PGSFrontendMetal.c`
hands the frames over. Taken where paraLLEl-GS is chosen and the frontend's
driver is Metal; with another driver it is Vulkan, if that can be had.

- No Metal source and no shader bank: the renderer's SPIR-V is made AIR as a
  pipeline is (`pgs_spv_air.c`, `pgs_air_writer.c`, a millisecond or two
  each), and kept in `pgs_pipelines_metal.bin`. `SPVG_AIR_WRITES` goes up
  with every change to what they write, or an old file's shaders are used.
- Apple's GPUs from the A14 and M1 on (the Apple7 family): the shaders need
  the functions of SIMD groups, and are made for 32 lanes. Seen in
  `context_reset`; on any other GPU the core's other Metal renderer draws.
- No descriptor indexing and no buffer addresses: the `_noindex` and
  `_nobda` builds of the shaders, 12 textures to a pass.
- What has no Vulkan equal in the tree's SPIR-V is refused by the translator
  with its line and opcode in the log, and so is a call the layer does not
  know: neither guesses.
- `tests/pgsmetal` draws every swdraw case on a stand-in for Metal with SIMD
  groups and holds it to Vulkan's picture. What Apple's compiler and GPUs
  make of the AIR only a Mac shows.

## libretro-common: RetroArch first

`libretro/libretro-common/` is a copy of RetroArch's `libretro-common/`
(https://github.com/libretro/RetroArch), file for file. No file there is
ever edited in this core.

- **Upstream first.** Anything the core needs changed in libretro-common
  (a fix, a new function, a new mode of an existing one) is made in
  RetroArch's `libretro-common/` first, as a patch against RetroArch,
  with its test under `libretro-common/samples/`. Once RetroArch has it,
  the core takes it by a resync. A core adaptation that is not a
  libretro-common change goes in the core's own files.
- **A resync is a copy, never a merge.** Every file here that RetroArch
  has is replaced by RetroArch's, so a change made only here is deleted
  by the next resync. Before one, compare the two: anything this copy has
  that RetroArch's lacks goes upstream first.
- **Bring in what the new files need.** A synced file that now needs
  another (a new source, a new header) brings it along, and the new
  source is added to every build that lists its neighbour: the
  Makefiles, the Android and CMake builds, the test scripts.
- **Follow moved declarations.** Where a function moved to another
  header, every call site includes the new one. A clean build of the
  core has no implicit-declaration warning: GCC 14 makes it an error, and
  older compilers cut the returned pointer to an int.
