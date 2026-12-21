/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface's transfer sizes (init_transfer) and its copy -> cache
 * hazard count (flush_pending_transfer) as they were before pgs_util.c's
 * pgs_transfer_upload_qwords, pgs_transfer_readback_bytes and
 * pgs_copy_cache_hazard (gs/gs_interface.cpp, cut from git), on stand-ins
 * for the state they read; the LOG of the limit first reached is a flag.
 * tests/pgs/pgs_transfer_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/swizzle_utils.h"

namespace RefTransfer
{
using namespace ParallelGS;
struct Copy { Reg64<TRXREGBits> trxreg; Reg64<BITBLTBUFBits> bitbltbuf; uint64_t host_data_size, host_data_size_offset, host_data_size_required; };
struct PageRect { uint32_t page_width, page_height; };
struct State
{
	struct { Copy copy; uint32_t required_qwords; } transfer_state;
	struct { uint32_t last_cpu_compatible_cache_TBP0, max_copy_cache_hazard_counter, current_copy_cache_hazard_counter; } state_tracker;
	uint32_t vram_size;

	uint32_t upload_qwords()
	{
		transfer_state.required_qwords =
					(transfer_state.copy.trxreg.desc.RRW *
					transfer_state.copy.trxreg.desc.RRH *
					get_bits_per_pixel(transfer_state.copy.bitbltbuf.desc.DPSM) + 63) / 64;
		return transfer_state.required_qwords;
	}

	uint32_t readback_bytes()
	{
		const uint32_t max_readback_bytes = vram_size;

			uint64_t wide_bytes = (uint64_t)transfer_state.copy.trxreg.desc.RRW *
			                      (uint64_t)transfer_state.copy.trxreg.desc.RRH *
			                      (uint64_t)get_bits_per_pixel(transfer_state.copy.bitbltbuf.desc.SPSM) / 8;

			uint32_t required_bytes = wide_bytes > (uint64_t)max_readback_bytes ? 0 : (uint32_t)wide_bytes;

		return required_bytes;
	}

	/* the count's step; seen if the LOG fired, the force-wait flag */
	void hazard(const PageRect &dst_rect, bool &seen, bool &heuristic_force_cpu_wait)
	{
		seen = false;
		heuristic_force_cpu_wait = false;
		// This is an arbitrarily chosen value to deal with known problematic games.
			constexpr uint32_t CopyCacheHazardLimit = 400;

			// Can we resolve this on CPU timeline?
			// Only bother with cases which are known to fix hazards.
			// Also, only bother with simple cases. No partial copies, etc ...
			if (dst_rect.page_width == 1 && dst_rect.page_height == 1 &&
			    transfer_state.copy.host_data_size_offset == 0 &&
			    transfer_state.copy.host_data_size == transfer_state.copy.host_data_size_required)
			{
				if (transfer_state.copy.bitbltbuf.desc.DBP == state_tracker.last_cpu_compatible_cache_TBP0)
				{
					state_tracker.current_copy_cache_hazard_counter++;

					if (state_tracker.max_copy_cache_hazard_counter < CopyCacheHazardLimit &&
					    state_tracker.current_copy_cache_hazard_counter == CopyCacheHazardLimit)
					{
						seen = true;
					}

					if (state_tracker.current_copy_cache_hazard_counter > state_tracker.max_copy_cache_hazard_counter)
					{
						state_tracker.max_copy_cache_hazard_counter = state_tracker.current_copy_cache_hazard_counter;
					}
				}
				else
					state_tracker.current_copy_cache_hazard_counter = 0;

				// Attempt a non-blocking write.

				// Be conservative, we only want to do this for games that really need it.
				// We must have seen at least a case of N back-to-back copies which all triggered a hazard.
				// This is a hint that the game is doing something deeply questionable.
				// This number of barriers isn't all that bad on first frame (we want to avoid 1000+ barriers).
				// Once we've observed this case, we will start to stall in order to ensure fixed performance.
				heuristic_force_cpu_wait = state_tracker.max_copy_cache_hazard_counter >= CopyCacheHazardLimit &&
				                                state_tracker.current_copy_cache_hazard_counter > 4;

		}
		else
			{
				state_tracker.current_copy_cache_hazard_counter = 0;
			}
	}
};
}
