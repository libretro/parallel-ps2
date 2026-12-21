// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#pragma once
#include <stddef.h>
#include "hash.h"
#include "granite_device.hpp"
#include "pgs_util.h"
#include "pgs_page_tracker.h"

/* The page tracker is C (pgs_page_tracker.c); this is its C++ face for
 * the GS interface: the names it had, and images handed over as handles.
 * An image the tracker keeps is one reference, released into C and
 * adopted back where it is given up. */
namespace ParallelGS
{
/* (the C's, pgs_util.h) */
typedef pgs_page_rect PageRect;

struct PageRectCLUT : PageRect
{
	uint32_t csa_mask;
};
static_assert(sizeof(PageRectCLUT) == sizeof(pgs_page_rect_clut) &&
              offsetof(pgs_page_rect_clut, csa_mask) == sizeof(PageRect), "PageRectCLUT is pgs_page_rect_clut");

enum PageTrackerFlushFlagBits : uint32_t
{
	PAGE_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT = PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT,
	// Flush all HOST -> LOCAL or LOCAL -> LOCAL copies.
	PAGE_TRACKER_FLUSH_COPY_BIT = PGS_TRACKER_FLUSH_COPY_BIT,
	// Flush all work copying VRAM into textures.
	PAGE_TRACKER_FLUSH_CACHE_BIT = PGS_TRACKER_FLUSH_CACHE_BIT,
	// Flush render pass.
	PAGE_TRACKER_FLUSH_FB_BIT = PGS_TRACKER_FLUSH_FB_BIT,
	PAGE_TRACKER_FLUSH_WRITE_BACK_BIT = PGS_TRACKER_FLUSH_WRITE_BACK_BIT,
	PAGE_TRACKER_FLUSH_FB_ALL = PGS_TRACKER_FLUSH_FB_ALL,
	PAGE_TRACKER_FLUSH_COPY_ALL = PGS_TRACKER_FLUSH_COPY_ALL,
	PAGE_TRACKER_FLUSH_CACHE_ALL = PGS_TRACKER_FLUSH_CACHE_ALL
};
using PageTrackerFlushFlags = uint32_t;

enum class FlushReason
{
	FBPointer = PGS_FLUSH_REASON_FB_POINTER,
	Overflow = PGS_FLUSH_REASON_OVERFLOW,
	TextureHazard = PGS_FLUSH_REASON_TEXTURE_HAZARD,
	CopyHazard = PGS_FLUSH_REASON_COPY_HAZARD,
	SubmissionFlush = PGS_FLUSH_REASON_SUBMISSION_FLUSH,
	PressureFlush = PGS_FLUSH_REASON_PRESSURE_FLUSH,
	HostAccess = PGS_FLUSH_REASON_HOST_ACCESS
};

class GSInterface;
/* The GS interface as the tracker's host (gs_interface.cpp) */
pgs_page_tracker_host gs_interface_page_tracker_host(GSInterface &cb);

class PageTracker
{
public:
	explicit PageTracker(GSInterface &cb)
	{
		const pgs_page_tracker_host host = gs_interface_page_tracker_host(cb);
		pgs_page_tracker_init(&t, &host);
	}
	~PageTracker() { pgs_page_tracker_free(&t); }
	PageTracker(const PageTracker &) = delete;
	PageTracker &operator=(const PageTracker &) = delete;

	/* (max_textures: the room of the palette list, and the cached
	 * textures made up front) */
	bool set_num_pages(unsigned num_pages, uint32_t max_textures)
	{
		return pgs_page_tracker_set_num_pages(&t, num_pages, max_textures) != 0;
	}

	void clear_cache_pages() { pgs_page_tracker_clear_cache_pages(&t); }
	void clear_copy_pages() { pgs_page_tracker_clear_copy_pages(&t); }

	void mark_external_write(const PageRect &rect) { pgs_page_tracker_mark_external_write(&t, &rect); }
	void mark_fb_write(const PageRect &rect) { pgs_page_tracker_mark_fb_write(&t, &rect); }
	void mark_fb_read(const PageRect &rect) { pgs_page_tracker_mark_fb_read(&t, &rect); }
	void mark_transfer_write(const PageRect &rect) { pgs_page_tracker_mark_transfer_write(&t, &rect); }
	bool mark_transfer_copy(const PageRect &dst_rect, const PageRect &src_rect)
	{
		return pgs_page_tracker_mark_transfer_copy(&t, &dst_rect, &src_rect) != 0;
	}

	void invalidate_texture_cache(uint32_t clut_instance_match)
	{
		pgs_page_tracker_invalidate_texture_cache(&t, clut_instance_match);
	}
	void invalidate_fb_write_short_term_references()
	{
		pgs_page_tracker_invalidate_fb_write_short_term_references(&t);
	}

	void mark_texture_read(const PageRect &rect) { pgs_page_tracker_mark_texture_read(&t, &rect); }
	void register_cached_clut_clobber(const PageRectCLUT &rect)
	{
		pgs_page_tracker_register_cached_clut_clobber(&t, reinterpret_cast<const pgs_page_rect_clut *>(&rect));
	}

	enum class UploadStrategy
	{
		GPU = PGS_UPLOAD_GPU,
		CPU = PGS_UPLOAD_CPU
	};
	UploadStrategy register_cached_texture(const PageRect *level_rects, uint32_t num_levels,
	                                       uint32_t csa_mask, uint32_t clut_instance,
	                                       granite_hash hash, Vulkan::ImageHandle image)
	{
		const uint32_t layers = image->state.info.layers;
		return static_cast<UploadStrategy>(pgs_page_tracker_register_cached_texture(
				&t, level_rects, num_levels, csa_mask, clut_instance, hash, image.release(), layers));
	}

	void register_short_term_cached_texture(const PageRect *level_rects, uint32_t num_levels, granite_hash hash)
	{
		pgs_page_tracker_register_short_term_cached_texture(&t, level_rects, num_levels, hash);
	}

	/* (a reference of the caller's own: the tracker keeps its) */
	Vulkan::ImageHandle find_cached_texture(granite_hash hash) const
	{
		auto *image = static_cast<Vulkan::Image *>(pgs_page_tracker_find_cached_texture(&t, hash));
		if (!image)
			return {};
		Vulkan::ImageHandle borrowed(image);
		Vulkan::ImageHandle owned = borrowed;
		borrowed.release();
		return owned;
	}

	uint64_t get_host_read_timeline(const PageRect &rect) const { return pgs_page_tracker_get_host_read_timeline(&t, &rect); }
	uint64_t get_host_write_timeline(const PageRect &rect) const { return pgs_page_tracker_get_host_write_timeline(&t, &rect); }
	uint64_t get_submitted_host_write_timeline(const PageRect &rect) const
	{
		return pgs_page_tracker_get_submitted_host_write_timeline(&t, &rect);
	}
	bool acquire_host_write(const PageRect &rect, uint64_t max_timeline)
	{
		return pgs_page_tracker_acquire_host_write(&t, &rect, max_timeline) != 0;
	}
	void commit_host_write(const PageRect &rect) { pgs_page_tracker_commit_host_write(&t, &rect); }
	void commit_punchthrough_host_write(const PageRect &rect) { pgs_page_tracker_commit_punchthrough_host_write(&t, &rect); }

	void flush_render_pass(FlushReason reason)
	{
		pgs_page_tracker_flush_render_pass(&t, static_cast<pgs_flush_reason>(reason));
	}

	uint64_t mark_submission_timeline(FlushReason reason = FlushReason::SubmissionFlush)
	{
		return pgs_page_tracker_mark_submission_timeline(&t, static_cast<pgs_flush_reason>(reason));
	}

	bool texture_may_super_sample(const PageRect &rect) const { return pgs_page_tracker_texture_may_super_sample(&t, &rect) != 0; }
	bool page_has_fb_read_write(const PageRect &rect) const { return pgs_page_tracker_page_has_fb_read_write(&t, &rect) != 0; }
	bool page_has_fb_write(const PageRect &rect) const { return pgs_page_tracker_page_has_fb_write(&t, &rect) != 0; }
	bool page_is_copy_cached_sensitive(const PageRect &rect) const
	{
		return pgs_page_tracker_page_is_copy_cached_sensitive(&t, &rect) != 0;
	}

	void mark_memory_pressure() { pgs_page_tracker_mark_memory_pressure(&t); }
	void flush_if_memory_pressure() { pgs_page_tracker_flush_if_memory_pressure(&t); }

private:
	pgs_page_tracker t;
};
}
