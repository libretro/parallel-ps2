/*
 * WorkEventCount's handshake, the struct and its functions: included twice
 * by WorkEventCount.h, once a variant, with
 *   WEC_TYPE      the struct's name
 *   WEC_WORK_T    the work eventcount's type
 *   WEC_FN(name)  a function's name
 *   WEC_WORK(op)  the work eventcount's operation op
 *   WEC_HAS_TIMED whether the timed wait is there
 *   WEC_SPIN_BUDGET() the reads to spin before the eventcount's own wait
 * No include guard on purpose.
 */

typedef struct WEC_TYPE
{
	WEC_WORK_T work;    /* producer -> worker            */
	retro_eventcount_t      empty;   /* worker -> producer            */
	/* The epoch the worker has consumed and whether it is idle, in one
	 * word: the low bit is idle, the rest the epoch. They were two
	 * atomics, and a waiter that reads two atomics reads two moments -
	 * it could take idle=1 from before the worker picked work up and the
	 * new epoch from after, and conclude "idle and caught up" of a state
	 * that never existed, returning from WaitForEmpty with work still
	 * outstanding. No ordering between two variables fixes that; one
	 * word does, because every transition publishes both halves at once. */
	retro_atomic_int_t      state;
	retro_atomic_int_t      dead;    /* Kill sets, Reset clears        */
} WEC_TYPE;

static INLINE void WEC_FN(init)(WEC_TYPE *w)
{
	WEC_WORK(init)(&w->work);
	retro_eventcount_init(&w->empty);
	retro_atomic_store_relaxed_int(&w->state,
			WORK_EVENTCOUNT_STATE(
				retro_atomic_load_relaxed_int(&w->work.epoch), 1));
	retro_atomic_store_relaxed_int(&w->dead, 0);
}

static INLINE void WEC_FN(free)(WEC_TYPE *w)
{
	retro_eventcount_free(&w->empty);
	WEC_WORK(free)(&w->work);
}

/* The epoch the worker has consumed, for its own comparisons. */
static INLINE uint32_t WEC_FN(seen)(const WEC_TYPE *w)
{
	return WORK_EVENTCOUNT_STATE_EPOCH(
			retro_atomic_load_relaxed_int((retro_atomic_int_t*)&w->state));
}

/* Worker took everything up to `epoch`; it is processing, not idle. One
 * store, so nobody can see the new epoch without also seeing that the
 * worker is busy with it. */
static INLINE int WEC_FN(consume)(WEC_TYPE *w, int epoch)
{
	retro_atomic_store_release_int(&w->state, WORK_EVENTCOUNT_STATE(epoch, 0));
	return 1;
}

/* Worker found nothing to do at `epoch`: publish "idle, having seen
 * epoch" for the empty-waiters, again as one store. A notify that lands
 * after the epoch was read and before this store leaves the state idle
 * at the older epoch, which is not empty, and the waiter keeps waiting -
 * which is the point. */
static INLINE void WEC_FN(go_idle)(WEC_TYPE *w, int epoch)
{
	retro_atomic_store_release_int(&w->state, WORK_EVENTCOUNT_STATE(epoch, 1));
	retro_eventcount_notify(&w->empty);
}

static INLINE void WEC_FN(notify)(WEC_TYPE *w)
{
	WEC_WORK(notify)(&w->work);
}

static INLINE int WEC_FN(check)(WEC_TYPE *w)
{
	int epoch;
	if (retro_atomic_load_acquire_int(&w->dead))
		return 0;
	/* Reading the epoch is what a non-blocking check is; cheaper than a
	 * prepare/cancel pair, which would pay the barrier. */
	epoch = retro_atomic_load_acquire_int(&w->work.epoch);
	if (WORK_EVENTCOUNT_EPOCH_BITS(epoch) != WEC_FN(seen)(w))
		return WEC_FN(consume)(w, epoch);
	WEC_FN(go_idle)(w, epoch);
	return 0;
}

/* The epoch to hand WEC_FN(drained)(), read before the worker
 * looks at its queue. */
static INLINE int WEC_FN(epoch)(WEC_TYPE *w)
{
	return retro_atomic_load_acquire_int(&w->work.epoch);
}

/* The worker has drained its queue up to a record the producer waits
 * on (MTGS's vsync): go idle now rather than at its next wait, which is
 * what wakes a producer parked in WEC_FN(wait_drained)().
 * `pending` is whether the queue still held anything when looked at
 * after `epoch` was read; anything still queued re-arms the work count
 * so the next wait drains it. */
static INLINE void WEC_FN(drained)(WEC_TYPE *w, int epoch, int pending)
{
	if (pending)
		WEC_FN(notify)(w);
	else if (!retro_atomic_load_acquire_int(&w->dead))
		WEC_FN(go_idle)(w, epoch);
}

static INLINE void WEC_FN(wait)(WEC_TYPE *w)
{
	const s32 spin_budget = WEC_SPIN_BUDGET();
	int epoch, key;

	if (retro_atomic_load_acquire_int(&w->dead))
		return;

	epoch = retro_atomic_load_acquire_int(&w->work.epoch);
	if (WORK_EVENTCOUNT_EPOCH_BITS(epoch) != WEC_FN(seen)(w))
	{
		WEC_FN(consume)(w, epoch);
		return;
	}

	WEC_FN(go_idle)(w, epoch);

	if (spin_budget)
	{
		s32 spins = spin_budget;
		while (spins-- > 0)
		{
			epoch = retro_atomic_load_acquire_int(&w->work.epoch);
			if (WORK_EVENTCOUNT_EPOCH_BITS(epoch) != WEC_FN(seen)(w))
			{
				WEC_FN(consume)(w, epoch);
				return;
			}
			if (retro_atomic_load_relaxed_int(&w->dead))
				return;
			WORK_EVENTCOUNT_RELAX();
		}
	}

	key = WEC_WORK(prepare_wait)(&w->work);
	if (WORK_EVENTCOUNT_EPOCH_BITS(key) != WEC_FN(seen)(w)
	 || retro_atomic_load_acquire_int(&w->dead))
	{
		WEC_WORK(cancel_wait)(&w->work);
		if (!retro_atomic_load_acquire_int(&w->dead))
			WEC_FN(consume)(w, key);
		return;
	}
	WEC_WORK(commit_wait)(&w->work, key);
	if (!retro_atomic_load_acquire_int(&w->dead))
		WEC_FN(consume)(w,
				retro_atomic_load_acquire_int(&w->work.epoch));
}

#if WEC_HAS_TIMED
static INLINE int WEC_FN(wait_timed)(WEC_TYPE *w, u32 timeout_ms)
{
	const s32 spin_budget = WEC_SPIN_BUDGET();
	int epoch, key;

	if (retro_atomic_load_acquire_int(&w->dead))
		return 1;

	epoch = retro_atomic_load_acquire_int(&w->work.epoch);
	if (WORK_EVENTCOUNT_EPOCH_BITS(epoch) != WEC_FN(seen)(w))
		return WEC_FN(consume)(w, epoch);

	WEC_FN(go_idle)(w, epoch);

	/* The same bounded spin as work_eventcount_wait before the park:
	 * the bound is for a wedged producer, and a park is the barrier
	 * and a kernel sleep/wake pair for work that is a few packets
	 * away. */
	if (spin_budget)
	{
		s32 spins = spin_budget;
		while (spins-- > 0)
		{
			epoch = retro_atomic_load_acquire_int(&w->work.epoch);
			if (WORK_EVENTCOUNT_EPOCH_BITS(epoch) != WEC_FN(seen)(w))
				return WEC_FN(consume)(w, epoch);
			if (retro_atomic_load_relaxed_int(&w->dead))
				return 1;
			WORK_EVENTCOUNT_RELAX();
		}
	}

	key = WEC_WORK(prepare_wait)(&w->work);
	if (WORK_EVENTCOUNT_EPOCH_BITS(key) != WEC_FN(seen)(w)
	 || retro_atomic_load_acquire_int(&w->dead))
	{
		WEC_WORK(cancel_wait)(&w->work);
		if (!retro_atomic_load_acquire_int(&w->dead))
			WEC_FN(consume)(w, key);
		return 1;
	}
	if (!WEC_WORK(commit_wait_timeout)(&w->work, key,
			(int64_t)timeout_ms * 1000))
	{
		epoch = retro_atomic_load_acquire_int(&w->work.epoch);
		if (epoch == key && !retro_atomic_load_acquire_int(&w->dead))
			return 0;   /* timed out with nothing pending */
	}
	if (!retro_atomic_load_acquire_int(&w->dead))
		WEC_FN(consume)(w,
				retro_atomic_load_acquire_int(&w->work.epoch));
	return 1;
}
#endif

/* Empty is one state, read as one word: the worker is idle AND the epoch
 * it went idle at is still the current one. Reading the state first and
 * the epoch second is what makes a late notify count as not-empty: a
 * notify after this load leaves the epoch ahead of the state, and the
 * caller waits. */
static INLINE int WEC_FN(is_empty)(WEC_TYPE *w)
{
	const int state = retro_atomic_load_acquire_int(&w->state);
	if (!WORK_EVENTCOUNT_STATE_IDLE(state))
		return 0;
	return WORK_EVENTCOUNT_STATE_EPOCH(state)
		== WORK_EVENTCOUNT_EPOCH_BITS(
			retro_atomic_load_acquire_int(&w->work.epoch));
}

static INLINE int WEC_FN(wait_empty)(WEC_TYPE *w)
{
	for (;;)
	{
		int key;
		if (retro_atomic_load_acquire_int(&w->dead))
			return 0;
		/* Idle alone is not empty: a notify can land after the worker's
		 * last check and before its park, and that work is outstanding.
		 * Empty is idle AND the worker went idle having seen everything. */
		if (WEC_FN(is_empty)(w))
			return 1;
		key = retro_eventcount_prepare_wait(&w->empty);
		if (retro_atomic_load_acquire_int(&w->dead))
		{
			retro_eventcount_cancel_wait(&w->empty);
			return 0;
		}
		if (WEC_FN(is_empty)(w))
		{
			retro_eventcount_cancel_wait(&w->empty);
			return 1;
		}
		retro_eventcount_commit_wait(&w->empty, key);
	}
}

/* Block until `drained(ctx)` reports that the worker has consumed
 * everything the producer queued; 0 if the worker is dead. For a
 * producer whose queue can answer that itself, which is a stronger
 * answer than the idle epoch: a worker can take a record before the
 * notify that announces it and go idle an epoch behind, and
 * WEC_FN(wait_empty)() would then hold the producer until the
 * worker's next wait. Woken by the worker going idle, which every drain
 * that empties the queue ends with. */
static INLINE int WEC_FN(wait_drained)(WEC_TYPE *w,
		int (*drained)(void *ctx), void *ctx)
{
	for (;;)
	{
		int key;
		if (retro_atomic_load_acquire_int(&w->dead))
			return 0;
		if (drained(ctx))
			return 1;
		key = retro_eventcount_prepare_wait(&w->empty);
		if (retro_atomic_load_acquire_int(&w->dead))
		{
			retro_eventcount_cancel_wait(&w->empty);
			return 0;
		}
		if (drained(ctx))
		{
			retro_eventcount_cancel_wait(&w->empty);
			return 1;
		}
		retro_eventcount_commit_wait(&w->empty, key);
	}
}

static INLINE void WEC_FN(kill)(WEC_TYPE *w)
{
	retro_atomic_store_release_int(&w->dead, 1);
	WEC_WORK(notify)(&w->work);
	retro_eventcount_notify(&w->empty);
}

static INLINE void WEC_FN(reset)(WEC_TYPE *w)
{
	retro_atomic_store_release_int(&w->dead, 0);
	retro_atomic_store_release_int(&w->state,
			WORK_EVENTCOUNT_STATE(
				retro_atomic_load_acquire_int(&w->work.epoch), 1));
}

