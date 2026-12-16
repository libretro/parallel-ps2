/* Copyright (C) 2026 The parallel-ps2 team. SPDX-License-Identifier: MIT */
#ifndef PCSX2_CDVD_DVD_VIDEO_H
#define PCSX2_CDVD_DVD_VIDEO_H
#include <boolean.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef bool (*cdvd_dvd_video_cancel_t)(void* opaque);
/* Loading/paused owner only. Game images and physical game discs are
 * untouched. Physical DVD-Video must complete key preparation before
 * guest execution; failure leaves the raw reader unmodified. */
bool cdvdPreparePhysicalDvdVideo(cdvd_dvd_video_cancel_t cancel, void* opaque);
#ifdef __cplusplus
}
#endif
#endif
