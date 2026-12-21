/* retro_asym_eventcount: no lost wakeup, the asymmetric protocol and the
 * symmetric one, with untimed and timed waits.
 *
 * A producer publishes a counter and notifies, in bursts with gaps of
 * random length, so the consumer parks often and the producer often
 * notifies a waiter that is registered but not asleep yet, or woken but
 * not gone yet -- the windows where a notify may skip its wake. The
 * consumer takes everything published and parks when it has caught up.
 * A lost wakeup leaves it asleep with work published; the watchdog
 * (the main thread, waiting on the consumer's progress) fails the run
 * after WATCHDOG_S seconds without progress.
 *
 * build.sh also builds this against a variant that arms the waiter in
 * prepare_wait instead of under the lock before it sleeps (the obvious
 * way to wake once per wait); that one loses a wakeup, and the run must
 * fail. MSVC C89. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_asym_eventcount.h>
#include <retro_timers.h>

#define ITEMS      400000
#define WATCHDOG_S 10

static retro_asym_eventcount_t s_ec;
static retro_atomic_int_t s_published;
static retro_atomic_int_t s_consumed;
static int s_timed;
static unsigned long s_parks;

static unsigned s_rng = 0x9e3779b9u;
static unsigned asymec_rand(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 17;
	s_rng ^= s_rng << 5;
	return s_rng;
}

static void asymec_producer(void *data)
{
	int i;
	(void)data;
	for (i = 1; i <= ITEMS; i++)
	{
		unsigned r = asymec_rand();
		retro_atomic_store_release_int(&s_published, i);
		retro_asym_eventcount_notify(&s_ec);
		/* mostly back to back, now and then a gap long enough for the
		 * consumer to catch up and park */
		if ((r & 63u) == 0)
		{
			volatile unsigned spin = (r >> 8) & 0x3fffu;
			while (spin)
				spin--;
		}
	}
}

static void asymec_consumer(void *data)
{
	int done = 0;
	(void)data;
	while (done < ITEMS)
	{
		int key;
		int now = retro_atomic_load_acquire_int(&s_published);
		if (now > done)
		{
			done = now;
			retro_atomic_store_release_int(&s_consumed, done);
			continue;
		}
		key = retro_asym_eventcount_prepare_wait(&s_ec);
		if (retro_atomic_load_acquire_int(&s_published) > done)
		{
			retro_asym_eventcount_cancel_wait(&s_ec);
			continue;
		}
		s_parks++;
		if (s_timed)
			retro_asym_eventcount_commit_wait_timeout(&s_ec, key, 1000000);
		else
			retro_asym_eventcount_commit_wait(&s_ec, key);
	}
}

/* 1 when the consumer took every item, 0 when it stalled */
static int asymec_run(int symmetric, int timed)
{
	sthread_t *p, *c;
	int last = -1;
	time_t since = time(NULL);
	int ok;

	if (!(symmetric ? retro_asym_eventcount_init_symmetric(&s_ec) : retro_asym_eventcount_init(&s_ec)))
	{
		printf("  FAIL: init\n");
		exit(1);
	}
	retro_atomic_store_relaxed_int(&s_published, 0);
	retro_atomic_store_relaxed_int(&s_consumed, 0);
	s_timed = timed;
	s_parks = 0;
	c = sthread_create(asymec_consumer, NULL);
	p = sthread_create(asymec_producer, NULL);
	for (;;)
	{
		int now = retro_atomic_load_acquire_int(&s_consumed);
		if (now >= ITEMS)
			break;
		if (now != last)
		{
			last = now;
			since = time(NULL);
		}
		else if (time(NULL) - since > WATCHDOG_S)
		{
			printf("  %s, %s: stalled at %d of %d, %d published (a lost wakeup)\n",
				symmetric ? "symmetric" : "asymmetric", timed ? "timed" : "untimed", now, ITEMS,
				retro_atomic_load_acquire_int(&s_published));
			fflush(stdout);
			/* the consumer is asleep for good: leave without joining */
			return 0;
		}
		retro_sleep(1);
	}
	sthread_join(p);
	sthread_join(c);
	ok = retro_atomic_load_acquire_int(&s_consumed) == ITEMS;
	printf("  %s, %s: %d items, %lu parks%s\n", symmetric ? "symmetric" : "asymmetric",
		timed ? "timed" : "untimed", ITEMS, s_parks, ok ? "" : " -- FAIL");
	retro_asym_eventcount_free(&s_ec);
	return ok;
}

int main(int argc, char **argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 3;
	int r;
	for (r = 0; r < rounds; r++)
	{
		if (!asymec_run(0, 0) || !asymec_run(0, 1) || !asymec_run(1, 0) || !asymec_run(1, 1))
		{
			printf("asymeventcount: FAIL\n");
			return 1;
		}
	}
	printf("asymeventcount: ok\n");
	return 0;
}
