/* SPDX-License-Identifier: LGPL-3.0+ */
/* Progressive component timing has its own active area. It is not the
 * cropped 640x448 NTSC field envelope. Keep mode selection in plain C so
 * the register predicate and geometry are tested without a Vulkan device. */
#ifndef PGS_CRTC_MODE_H
#define PGS_CRTC_MODE_H
#if defined(_MSC_VER)
#define PGS_CRTC_INLINE __inline
#elif defined(__GNUC__)
#define PGS_CRTC_INLINE __inline__
#else
#define PGS_CRTC_INLINE
#endif
typedef struct pgs_crtc_mode
{
 unsigned width, height, divider;
 int offset_x, offset_y;
} pgs_crtc_mode;
static PGS_CRTC_INLINE int pgs_crtc_dtv480_mode(unsigned cmod, unsigned lc, unsigned interlaced,
 unsigned visible_lines, pgs_crtc_mode* out)
{
 /* SMODE1: CMOD=0, LC=32; SMODE2.INT=0; SYNCV.VDP=480 or the SDK's 483-line phase count.
  * Requiring the timing's active line count leaves other analog and
  * progressive timing families on their existing paths. */
 if (cmod || lc != 32u || interlaced || (visible_lines != 480u && visible_lines != 483u)) return 0;
 out->width = 720u;
 out->height = 480u;
 out->divider = 2u;
 out->offset_x = 116;
 out->offset_y = 35;
 return 1;
}
/* Opt-in full PAL movie raster; the ordinary timing envelope stays 480. */
static PGS_CRTC_INLINE unsigned pgs_crtc_pal_movie_height(unsigned enabled, unsigned height,
 unsigned cmod, unsigned interlaced, unsigned en1, unsigned dh1, unsigned en2, unsigned dh2)
{
 if (enabled && height == 480u && !cmod && !interlaced &&
     ((en1 && dh1 == 511u) || (en2 && dh2 == 511u))) return 512u;
 return height;
}
#endif
