/*
 * WorkEventCount - the "tell a worker thread there is new work" handshake,
 * as two libretro-common eventcounts and nothing else.
 *
 * This replaces common/Threading.h's WorkSema class. The state it needs is
 * two eventcounts and three ints, and the caller owns them: an MTGS or an
 * MTVU embeds a WorkEventCount and calls these free functions. There is no
 * pcsx2 wrapper class, no common/ helper, no hand-rolled state machine --
 * the whole point of the move is to call straight into libretro-common.
 *
 * Two directions, each an eventcount:
 *
 *   work  (producer -> worker, "work was added"): retro_asym_eventcount.
 *         Its notify is a release store and a relaxed load, no lock
 *         prefix -- that is what the EE pays per GS packet, and it is the
 *         reason for the whole change. Where retro_procbarrier has no
 *         tier the eventcount runs its symmetric protocol for life,
 *         decided at init; the caller never has to know which.
 *
 *   empty (worker -> producer, "I drained everything so far and went
 *         idle"): the plain retro_eventcount. Read once a frame, so its
 *         cost does not matter, and its prepare/commit contract is what
 *         the old STATE_FLAG_WAITING_EMPTY handshake was reinventing.
 *
 * Contract, matching the class it replaces exactly:
 *   - NotifyOfWork:      publish that work was added.
 *   - CheckForWork:      true once per burst of notifies; a false return
 *                        means the worker is now idle and empty-waiters
 *                        are told so.
 *   - WaitForWork:       return at once with work pending; else spin
 *                        SpinBudget() reads and park -- the one place the
 *                        process-wide barrier is paid.
 *   - WaitForWorkTimed:  as WaitForWork, false only on a timeout with
 *                        nothing pending (true means work or dead).
 *   - WaitForEmpty:      block until the worker consumed every notify so
 *                        far AND went idle; false if the worker is dead.
 *   - Kill / Reset:      dead threads process nothing and make every wait
 *                        return; Reset revives.
 */

#ifndef PCSX2_WORK_EVENTCOUNT_H
#define PCSX2_WORK_EVENTCOUNT_H

#include "../common/Pcsx2Types.h"
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/retro_asym_eventcount.h>

/* CPU relax hint for the bounded pre-park spin. Self-contained on
 * purpose: this header must not pull in common/Threading.h, which is the
 * dependency being removed. */
#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#if defined(_MSC_VER)
#define WORK_EVENTCOUNT_RELAX() _mm_pause()
#else
#define WORK_EVENTCOUNT_RELAX() __builtin_ia32_pause()
#endif
#elif defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__)
#if defined(_MSC_VER)
#define WORK_EVENTCOUNT_RELAX() __yield()
#else
#define WORK_EVENTCOUNT_RELAX() __asm__ __volatile__("yield" ::: "memory")
#endif
#else
#define WORK_EVENTCOUNT_RELAX() ((void)0)
#endif

/* The epoch is kept in 31 bits, which is what the eventcount's own
 * comparisons amount to: it only ever asks whether two epochs are the
 * same one. */
#define WORK_EVENTCOUNT_STATE(epoch, idle) \
	((int)((((uint32_t)(epoch)) << 1) | ((uint32_t)(idle) & 1u)))
#define WORK_EVENTCOUNT_STATE_EPOCH(state) (((uint32_t)(state)) >> 1)
#define WORK_EVENTCOUNT_STATE_IDLE(state)  (((uint32_t)(state)) & 1u)
#define WORK_EVENTCOUNT_EPOCH_BITS(epoch)  ((((uint32_t)(epoch)) << 1) >> 1)

/* Iterations of a read-only spin worth spending to dodge a kernel
 * sleep/wake pair; 0 on single-core hosts. Defined in MTGS.c. */
#ifdef __cplusplus
extern "C" {
#endif
extern s32 WorkEventCount_SpinBudget(void);
#ifdef __cplusplus
}
#endif

/* The work direction's two variants, one struct and one set of functions
 * each, from one body (WorkEventCountBody.h), so neither pays a branch:
 *
 *   WorkEventCount, work_eventcount_*: the asymmetric eventcount, notify a
 *     release store, a park the process-wide barrier. For a worker that is
 *     mostly awake, fed by the EE (MTGS, MTVU).
 *
 *   WorkEventCountSym, work_eventcount_sym_*: the plain retro_eventcount,
 *     notify a locked increment, a park its address wait (a futex, Windows'
 *     WaitOnAddress, the consoles' own) with no mutex. For a worker fed
 *     many small jobs that parks between them (the software rasterizer's).
 *     It was the asymmetric one in its symmetric mode, whose park and wake
 *     are a mutex and a condition variable: the wake under the mutex sent
 *     the woken worker straight into it, a second futex call each time.
 *     It spins only as the eventcount itself does before its wait (a few
 *     microseconds); WorkEventCount_SpinBudget's reads on top were a busy
 *     wait that took a fifth of the software renderer's CPU time and bought
 *     no frame rate. The asymmetric variant keeps them: its park pays the
 *     process-wide barrier. */
#define WEC_TYPE WorkEventCount
#define WEC_WORK_T retro_asym_eventcount_t
#define WEC_FN(name) work_eventcount_##name
#define WEC_WORK(op) retro_asym_eventcount_##op
#define WEC_HAS_TIMED 1
#define WEC_SPIN_BUDGET() WorkEventCount_SpinBudget()
#include "WorkEventCountBody.h"
#undef WEC_TYPE
#undef WEC_WORK_T
#undef WEC_FN
#undef WEC_WORK
#undef WEC_HAS_TIMED
#undef WEC_SPIN_BUDGET

#define WEC_TYPE WorkEventCountSym
#define WEC_WORK_T retro_eventcount_t
#define WEC_FN(name) work_eventcount_sym_##name
#define WEC_WORK(op) retro_eventcount_##op
#define WEC_HAS_TIMED 0
#define WEC_SPIN_BUDGET() 0
#include "WorkEventCountBody.h"
#undef WEC_TYPE
#undef WEC_WORK_T
#undef WEC_FN
#undef WEC_WORK
#undef WEC_HAS_TIMED
#undef WEC_SPIN_BUDGET

#endif
