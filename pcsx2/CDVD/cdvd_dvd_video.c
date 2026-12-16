/* Copyright (C) 2026 The parallel-ps2 team. SPDX-License-Identifier: MIT */
#include <streams/rdvd_css_disc.h>
#include "cdvd_dvd_video.h"
#include "cdvd_iso.h"
#include "CDVDcommon.h"

static bool cdvdMovieTransform(void* opaque, u64 offset, void* data, size_t bytes)
{
	const rdvd_css_disc_t* context = (const rdvd_css_disc_t*)opaque;
	if (offset % 2048 || offset / 2048 > 0xffffffffu)
		return false;
	return rdvd_css_disc_transform(context, (uint32_t)(offset / 2048), data, bytes);
}

static void cdvdMovieDispose(void* opaque)
{
	rdvd_css_disc_free((rdvd_css_disc_t*)opaque);
}

bool cdvdPreparePhysicalDvdVideo(cdvd_dvd_video_cancel_t cancel, void* opaque)
{
	rdvd_css_disc_t* context;
	enum rdvd_css_disc_error error = RDVD_CSS_DISC_OK;
	if (!CDVDsys_IsPhysical() || DoCDVDdetectDiskType() != CDVD_TYPE_DVDV)
		return true;
	context = rdvd_css_disc_prepare(CDVDsys_GetFile(CDVD_SOURCE_ISO), cancel, opaque, &error);
	if (!context)
	{
		log_cb(RETRO_LOG_ERROR, "CDVD: physical DVD-Video key preparation failed (%u).\n",
				(unsigned)error);
		return false;
	}
	if (!cdvdImageSetTransform(cdvdMovieTransform, context, cdvdMovieDispose))
	{
		rdvd_css_disc_free(context);
		log_cb(RETRO_LOG_ERROR, "CDVD: unable to install the DVD-Video sector reader.\n");
		return false;
	}
	return true;
}
