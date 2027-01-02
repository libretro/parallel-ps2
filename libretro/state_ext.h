/* The savestate's extension block: what a state needs beyond the
 * emulator's own blocks so that loading it and running on gives the
 * frames, audio and input timing that running on from where it was taken
 * gives. C89.
 *
 * It carries the frame a drain left for the next retro_run (MTGSOwner.h),
 * the audio queued and not yet handed to the frontend with where that
 * frame's audio ends (audio_queue.h), and the IPU slice decoders' state
 * outside ipu_cmd (ipu_decode_state.h), and whether the expansion-only
 * IOP bank allocation has already been attempted. That value keeps
 * failed-allocation fallback deterministic across state loads/runahead.
 * Version 3 also records the boot-latched display patch mode; the loader
 * compares it before changing the machine, rather than restoring a mode
 * into backing allocated for a different configuration.
 *
 * It is the last thing in the state and ends in a footer - its size, a
 * version and a magic - so a state is recognised as having one from its
 * last bytes, and a state written before it existed loads as it did,
 * with the block's contents set to an idle machine's. Version 1 extensions
 * remain readable and default to no expansion allocation attempt. Versions
 * 1 and 2 have the original display mode. Version 4 additionally records
 * the Ridge Racer V physical layout while retaining Version 3 Tekken modes.
 * Version 5 adds the PS1 movie decoder's state (pcsx2/Mdec.h); a state of
 * an earlier version leaves the decoder as it is.
 * Version 6 adds the bridge to the PS1 GPU (pcsx2/ps2/pgifio.h), likewise.
 * Fixed size, so retro_serialize_size stays the same from frame to frame. */
#ifndef LRPS2_STATE_EXT_H
#define LRPS2_STATE_EXT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes the block takes, footer included. */
size_t state_ext_size(void);

/* Latched before renderer construction. Different physical framebuffer
 * layouts cannot share a state; validate before changing any subsystem. */
void state_ext_set_display_layout(uint32_t width, uint32_t mode, uint32_t crc);
int state_ext_rr5_display_compatible(const void *state, size_t size);

/* Writes the block, state_ext_size() bytes, at dst. EE paused. */
void state_ext_write(void *dst);

/* The size of the state without its extension block: size itself when
 * the state has none. */
size_t state_ext_strip(const void *state, size_t size);

/* Reject a different restart-time display mode before any machine writes.
 * Legacy untagged states are compatible only with the original mode. */
int state_ext_display_compatible(const void *state, size_t size, int active_mode);

/* Loads the block at the end of a state of size bytes, or an idle
 * machine's values when it has none. EE paused. */
void state_ext_read(const void *state, size_t size);

#ifdef __cplusplus
}
#endif

#endif
