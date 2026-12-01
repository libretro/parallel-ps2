/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef PGS_HOST_COPY_H
#define PGS_HOST_COPY_H

/* A host-to-local transfer flushed in parts (a palette load or a textured
 * draw between its packets) goes to the GPU once per part, each with all
 * the bytes received so far. vram_copy.comp skips the pixels an earlier
 * part wrote (host_offset_qwords), so a part's scratch holds only the
 * bytes from the first one it reads: each byte is copied and stored once,
 * however many parts there are, not the whole transfer again per part. */

#include <stddef.h>

#if defined(_MSC_VER)
#define PGS_HOST_COPY_INLINE __forceinline
#elif defined(__GNUC__)
#define PGS_HOST_COPY_INLINE __inline__ __attribute__((always_inline))
#else
#define PGS_HOST_COPY_INLINE
#endif

/* The first payload byte the copy shader reads for a part flushed after
 * `flushed` bytes of `size`, rounded down to the 16 bytes its source
 * references are aligned to. Two kinds of pixel reach before the flush
 * point: a 24-bit one it cut through, written in this part, and, for
 * PSMT4 written a byte at a time (fused), the pixel two rows above one
 * received, which its thread writes with it. */
static PGS_HOST_COPY_INLINE size_t pgs_host_copy_first(size_t size, size_t flushed,
		int dest_24bit, int fused_nibble, unsigned width)
{
	size_t first = flushed < size ? flushed : size;

	if (dest_24bit)
		first -= first % 3;
	else if (fused_nibble)
		first = first > (size_t)width + 2 ? first - width - 2 : 0;
	return first & ~(size_t)15;
}

#endif
