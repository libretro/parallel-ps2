/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEPTH_ADDRESS_H
#define GS_DEPTH_ADDRESS_H
#include <stdint.h>
#if defined(_MSC_VER)
#define GS_DEPTH_INLINE static __inline
#else
#define GS_DEPTH_INLINE static __inline__
#endif
/* Only explicitly selected eight-MiB backing interprets reserved bit 9.
 * Hardware register layouts and their raw saved bytes stay unchanged. */
GS_DEPTH_INLINE uint32_t gs_depth_page_mask(uint32_t bytes)
{
	return bytes == 8388608u ? 1023u : 511u;
}
GS_DEPTH_INLINE uint32_t gs_depth_block_mask(uint32_t bytes)
{
	return bytes == 8388608u ? 32767u : 16383u;
}
GS_DEPTH_INLINE uint32_t gs_depth_page_decode(uint32_t raw, uint32_t bytes)
{
	return raw & gs_depth_page_mask(bytes);
}
GS_DEPTH_INLINE int gs_depth_compatible_decode(uint32_t a, uint32_t b, uint32_t bytes)
{
	return ((a ^ b) & (0x0f000000u | gs_depth_page_mask(bytes))) == 0;
}
/* FRAME has a spare bit immediately after FBP. DISPFB does not: its
 * following bits hold the pitch, so an expanded display view uses bit
 * 20 instead. The raw hardware fields retain their original widths. */
GS_DEPTH_INLINE uint32_t gs_frame_page_decode(uint32_t raw, uint32_t bytes)
{
	return raw & gs_depth_page_mask(bytes);
}
GS_DEPTH_INLINE int gs_frame_compatible_decode(uint32_t a, uint32_t b, uint32_t bytes)
{
	return ((a ^ b) & (0x3f3f0000u | gs_depth_page_mask(bytes))) == 0;
}
GS_DEPTH_INLINE uint32_t gs_display_page_decode(uint32_t raw, uint32_t bytes)
{
	return (raw & 511u) | (bytes == 8388608u ? ((raw >> 11) & 512u) : 0u);
}
#undef GS_DEPTH_INLINE
#endif
