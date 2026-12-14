/* The page tracker test's stand-in for the GS interface: what the old
 * C++ tracker asks of it, recorded (pgs_page_tracker_equiv.cpp). */
#pragma once
#include <stdint.h>
#include "pgs_page_tracker_reference.hpp"

namespace ParallelGS
{
/* the palette list's room, small so that it fills */
static constexpr uint32_t MaxTextures = 24;

void pgs_tracker_test_record(uint32_t a, uint64_t b, uint64_t c);
uint64_t pgs_tracker_test_timeline();

class GSInterface
{
public:
	void flush(PageTrackerFlushFlags flags, FlushReason reason) { pgs_tracker_test_record(1, flags, uint64_t(reason)); }
	void sync_host_vram_page(uint32_t page, uint32_t block_mask) { pgs_tracker_test_record(2, page, block_mask); }
	void sync_vram_host_page(uint32_t page) { pgs_tracker_test_record(3, page, 0); }
	void sync_shadow_page(uint32_t page) { pgs_tracker_test_record(4, page, 0); }
	void invalidate_texture_hash(Util::Hash hash, bool clut) { pgs_tracker_test_record(5, hash, clut); }
	void forget_in_render_pass_memoization() { pgs_tracker_test_record(6, 0, 0); }
	void recycle_image_handle(Vulkan::ImageHandle image) { pgs_tracker_test_record(7, image->id, 0); }
	void forget_short_term_textures() { pgs_tracker_test_record(8, 0, 0); }
	uint64_t query_timeline() { pgs_tracker_test_record(9, 0, 0); return pgs_tracker_test_timeline(); }
	void mark_texture_state_dirty_with_flush() { pgs_tracker_test_record(10, 0, 0); }
};
}
