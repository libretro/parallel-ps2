/* Copyright (c) 2026 The RetroArch team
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


#ifndef GRANITE_OWNED_H
#define GRANITE_OWNED_H

/* State with one owner at a time, and no lock.
 *
 * The device's queues, submissions, command pools, buffer blocks, memory
 * heaps, descriptor arenas and framebuffer cache are touched only by the
 * thread that drives the renderer. MTGS hands that role from thread to
 * thread one at a time (the GS thread, or the frontend's thread or its
 * video thread inside a context callback), with a happens-before at each
 * handoff. Every other thread reaches the device only through what is
 * lock-free already: the caches, the object pools, the deletion inbox,
 * and timeline waits.
 *
 * GRANITE_OWNED_ENTER / GRANITE_OWNED_LEAVE bracket a scope that relies on
 * that. They are nothing in a normal build. Built with
 * GRANITE_OWNERSHIP_CHECK, the first records the thread inside and aborts
 * when a second thread enters while the first is still there; the
 * owner's own nested entries are counted (by the owner alone, so a plain
 * count). tests/pgsowner builds the core that way and runs the renderer
 * suites. MSVC C89. */

#ifndef GRANITE_OWNERSHIP_CHECK

#define GRANITE_OWNED_ENTER() ((void)0)
#define GRANITE_OWNED_LEAVE() ((void)0)

#else

#include <stdio.h>
#include <stdlib.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <rthreads/rthreads.h>

typedef struct granite_owned_state
{
	retro_atomic_ptr_t owner;
	unsigned depth; /* the owner's own */
} granite_owned_state;

/* (one for the process; zero is no owner) */
#ifdef __cplusplus
extern "C" {
#endif
extern granite_owned_state granite_owned;
#ifdef __cplusplus
}
#endif

static INLINE void granite_owned_enter(const char *where)
{
	void *self = (void *)(uintptr_t)sthread_get_current_thread_id();
	if (retro_atomic_load_acquire_ptr(&granite_owned.owner) == self)
	{
		granite_owned.depth++;
		return;
	}
	if (!retro_atomic_cas_ptr(&granite_owned.owner, NULL, self))
	{
		fprintf(stderr, "GRANITE_OWNERSHIP_CHECK: two threads in the device at once (%s)\n", where);
		abort();
	}
	granite_owned.depth = 1;
}

static INLINE void granite_owned_leave(void)
{
	if (--granite_owned.depth == 0)
		retro_atomic_store_release_ptr(&granite_owned.owner, NULL);
}

#define GRANITE_OWNED_ENTER() granite_owned_enter(__FILE__)
#define GRANITE_OWNED_LEAVE() granite_owned_leave()

#endif

#endif
