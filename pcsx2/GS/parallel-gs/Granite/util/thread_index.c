/* Copyright (c) 2017-2022 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "thread_id.h"

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#if defined(_MSC_VER)
#define GRANITE_THREAD_LOCAL __declspec(thread)
#else
#define GRANITE_THREAD_LOCAL __thread
#endif

/* Granite's log (logging.hpp), the frontend's from any thread. */
void pgs_log(int level, const char *fmt, ...);

static GRANITE_THREAD_LOCAL unsigned thread_id_to_index = ~0u;
/* The device generation thread_id_to_index was handed out under. Each
 * device starts a generation with its own pools, so an index from an
 * earlier one is given up and the thread asks again. */
static GRANITE_THREAD_LOCAL unsigned thread_id_generation = 0;

/* Index 0 belongs to the thread that set up the device (it registers
 * itself); the counter hands out 1 upward, afresh for every device. A
 * new generation is published after its count and counter, so a thread
 * that sees it sees them. */
static retro_atomic_int_t next_thread_index = RETRO_ATOMIC_INT_INITIALIZER(1);
static retro_atomic_int_t thread_index_count = RETRO_ATOMIC_INT_INITIALIZER(1);
static retro_atomic_int_t thread_index_generation = RETRO_ATOMIC_INT_INITIALIZER(1);

void granite_thread_index_count(unsigned count)
{
	retro_atomic_store_release_int(&thread_index_count, (int)(count ? count : 1));
	retro_atomic_store_release_int(&next_thread_index, 1);
	retro_atomic_fetch_add_seq_cst_int(&thread_index_generation, 1);
}

unsigned granite_thread_index(void)
{
	unsigned gen = (unsigned)retro_atomic_load_seq_cst_int(&thread_index_generation);
	unsigned ret = thread_id_to_index;
	if (ret == ~0u || thread_id_generation != gen)
	{
		unsigned count = (unsigned)retro_atomic_load_acquire_int(&thread_index_count);
		unsigned idx = (unsigned)retro_atomic_fetch_add_int(&next_thread_index, 1);
		if (idx >= count)
		{
			/* More recording threads than the device has pools. Sharing
			 * index 0 races the owning thread on one VkCommandPool; the
			 * count in GSRendererPGS is what needs raising. */
			pgs_log(3, "Thread %llu needs a command pool but the device has only %u; sharing pool 0.\n",
			        (unsigned long long)sthread_get_current_thread_id(), count);
			idx = 0;
		}
		else
			pgs_log(1, "Thread %llu takes command pool index %u.\n",
			        (unsigned long long)sthread_get_current_thread_id(), idx);
		thread_id_to_index = idx;
		thread_id_generation = gen;
		ret = idx;
	}
	return ret;
}

void granite_thread_index_register(unsigned index)
{
	thread_id_to_index = index;
	thread_id_generation = (unsigned)retro_atomic_load_seq_cst_int(&thread_index_generation);
}
