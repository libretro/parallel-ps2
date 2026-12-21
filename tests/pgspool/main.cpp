/* paraLLEl-GS's lock-free pools (Granite util/slot_pool.c, deferred_list.c), under
 * threads that take and give back at once.
 *
 *   - ThreadSafeObjectPool: every thread allocates, swaps its object into
 *     a shared slot and frees whatever it swapped out, so objects are
 *     freed on threads other than the one that made them. Each object
 *     carries an in-use flag set on allocation: a slot handed to two
 *     threads at once trips it, and so does a torn free list;
 *   - growth: one thread holds enough objects live to need many blocks,
 *     every one distinct. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

/* Widen the window a pop leaves between reading the top's next and its
 * CAS, every few pops: on a host with few cores the ABA interleaving
 * would otherwise almost never be hit (slot_pool.c, built with
 * GRANITE_SLOT_POOL_TEST_HOOK). */
static thread_local unsigned s_pops;
extern "C" void granite_slot_pool_between_read_and_cas(void)
{
	if ((++s_pops & 7) == 0)
		sthread_yield();
}

#include "slot_pool.h"
#include <new>
#include "deferred_list.h"

namespace
{
struct Obj
{
	explicit Obj(uint32_t owner_) : owner(owner_) {}
	uint32_t owner;
	uint32_t payload[7];
};

enum { THREADS = 4, SHARED = 16, LIVE = 20000 };

/* Objs in the slot pool's slots, as the device keeps its handles */
struct ObjPool
{
	granite_slot_pool pool;
	ObjPool() { granite_slot_pool_init(&pool, sizeof(Obj), alignof(Obj)); }
	~ObjPool() { granite_slot_pool_clear(&pool); }
	Obj *allocate(uint32_t id)
	{
		void *mem = granite_slot_pool_take(&pool);
		return mem ? new(mem) Obj(id) : nullptr;
	}
	void free(Obj *o) { o->~Obj(); granite_slot_pool_give(&pool, o); }
} s_pool;
retro_atomic_ptr_t s_shared[SHARED];
retro_atomic_int_t s_fails;
int s_iters;

bool claim(Obj *o)
{
	/* payload[0] is the flag: 0 free, 1 in use. A second claim before
	 * the release means two holders. */
	auto *flag = reinterpret_cast<retro_atomic_int_t *>(&o->payload[0]);
	return retro_atomic_cas_int(flag, 0, 1);
}

void release(Obj *o)
{
	auto *flag = reinterpret_cast<retro_atomic_int_t *>(&o->payload[0]);
	retro_atomic_store_release_int(flag, 0);
}

void worker(void *arg)
{
	const uint32_t id = uint32_t(uintptr_t(arg));
	uint32_t rng = id * 2654435761u + 1;
	for (int i = 0; i < s_iters; i++)
	{
		rng = rng * 1664525u + 1013904223u;
		const unsigned k = (rng >> 16) % SHARED;

		Obj *o = s_pool.allocate(id);
		if (!o || !claim(o))
		{
			retro_atomic_inc_int(&s_fails);
			return;
		}
		o->payload[1] = id;
		Obj *old = static_cast<Obj *>(retro_atomic_exchange_ptr(&s_shared[k], o));
		if (old)
		{
			release(old);
			s_pool.free(old);
		}
	}
}
}

/* The deferred list (the device's deletion inbox): pushers on every thread,
 * one thread draining as they go; every value comes out exactly once. */
enum { PUSHERS = 3, PER_PUSHER = 100000 };
static granite_deferred_list s_deferred;

/* Everything pushed so far, newest first, to @func, each node given back */
template <typename F>
static void drain(granite_deferred_list &list, F &&func)
{
	granite_deferred_node *n = granite_deferred_list_take(&list);
	while (n)
	{
		granite_deferred_node *next = n->next;
		func(*static_cast<const uint32_t *>(granite_deferred_list_value(&list, n)));
		granite_deferred_list_release(&list, n);
		n = next;
	}
}
retro_atomic_int_t s_pushers_done;
static unsigned char s_seen[PUSHERS * PER_PUSHER];

static void pusher(void *arg)
{
	const uint32_t base = uint32_t(uintptr_t(arg)) * PER_PUSHER;
	for (uint32_t i = 0; i < PER_PUSHER; i++)
	{
		const uint32_t value = base + i;
		if (!granite_deferred_list_push(&s_deferred, &value))
			retro_atomic_inc_int(&s_fails);
	}
	retro_atomic_inc_int(&s_pushers_done);
}

static int deferred_check(void)
{
	sthread_t *t[PUSHERS];
	int i, missing = 0, twice = 0;
	auto take = [&](uint32_t v) {
		if (v >= uint32_t(PUSHERS * PER_PUSHER) || s_seen[v]++)
			twice++;
	};
	retro_atomic_int_init(&s_pushers_done, 0);
	granite_deferred_list_init(&s_deferred, sizeof(uint32_t), alignof(uint32_t));
	for (i = 0; i < PUSHERS; i++)
		t[i] = sthread_create(pusher, (void *)uintptr_t(i));
	while (retro_atomic_load_acquire_int(&s_pushers_done) < PUSHERS)
		drain(s_deferred, take);
	for (i = 0; i < PUSHERS; i++)
		sthread_join(t[i]);
	drain(s_deferred, take);
	granite_deferred_list_free(&s_deferred);
	for (i = 0; i < PUSHERS * PER_PUSHER; i++)
		if (!s_seen[i])
			missing++;
	if (missing || twice)
	{
		printf("  FAIL: deferred list: %d values lost, %d seen twice\n", missing, twice);
		return 1;
	}
	printf("  ok: deferred list: %d values pushed on %d threads, each drained once\n", PUSHERS * PER_PUSHER, PUSHERS);
	return 0;
}

/* Obj's constructor leaves payload alone: payload[0] is the in-use flag,
 * which must outlive a free and an allocate, or a slot handed to two
 * threads would just reset it. */
int main(int argc, char **argv)
{
	sthread_t *t[THREADS];
	int i;
	s_iters = argc > 1 ? atoi(argv[1]) : 200000;
	retro_atomic_int_init(&s_fails, 0);
	for (i = 0; i < SHARED; i++)
		retro_atomic_ptr_init(&s_shared[i], nullptr);

	/* Slots keep their alignment past the size asked for: 12-byte slots
	 * aligned to 8 and 16, 300 of them (more than the first block). */
	{
		static const size_t aligns[] = { 8, 16, 64 };
		for (size_t k = 0; k < 3; k++)
		{
			granite_slot_pool pool;
			static void *slots[300];
			int bad = 0;
			granite_slot_pool_init(&pool, 12, aligns[k]);
			for (i = 0; i < 300; i++)
			{
				slots[i] = granite_slot_pool_take(&pool);
				if (!slots[i] || (uintptr_t(slots[i]) & (aligns[k] - 1)))
					bad++;
			}
			for (i = 0; i < 300; i++)
				if (slots[i])
					granite_slot_pool_give(&pool, slots[i]);
			granite_slot_pool_clear(&pool);
			if (bad)
			{
				printf("  FAIL: %d slots of 12 bytes not aligned to %u\n", bad, unsigned(aligns[k]));
				return 1;
			}
		}
		printf("  ok: slots aligned to 8, 16 and 64\n");
	}

	/* A deferred list taken whole and kept as its nodes, as a frame
	 * keeps them (Device::take_deferred): two takes linked one after the
	 * other, each newest first, then retired in that order and given
	 * back. The nodes go back to the pool, so a third round reuses them. */
	{
		granite_deferred_list list;
		granite_deferred_list_init(&list, sizeof(uint32_t), alignof(uint32_t));
		for (int round = 0; round < 3; round++)
		{
			granite_deferred_node *head = nullptr, **tail = &head;
			uint32_t want[200], got = 0;
			int bad = 0, w = 0;
			for (int take = 0; take < 2; take++)
			{
				for (i = 0; i < 100; i++)
				{
					const uint32_t value = uint32_t(take * 100 + i);
					granite_deferred_list_push(&list, &value);
				}
				for (i = 99; i >= 0; i--)
					want[w++] = uint32_t(take * 100 + i);
				granite_deferred_node *n = granite_deferred_list_take(&list);
				*tail = n;
				while (n->next)
					n = n->next;
				tail = &n->next;
			}
			for (granite_deferred_node *n = head; n;)
			{
				granite_deferred_node *next = n->next;
				if (got >= 200 || *static_cast<const uint32_t *>(granite_deferred_list_value(&list, n)) != want[got])
					bad++;
				got++;
				granite_deferred_list_release(&list, n);
				n = next;
			}
			if (bad || got != 200 || granite_deferred_list_take(&list))
			{
				printf("  FAIL: deferred list kept as nodes: %d out of order, %u of 200\n", bad, got);
				return 1;
			}
		}
		granite_deferred_list_free(&list);
		printf("  ok: deferred list kept as its nodes, in order, three rounds\n");
	}

	/* Growth: LIVE objects at once, all distinct. */
	{
		static Obj *live[LIVE];
		int dup = 0;
		for (i = 0; i < LIVE; i++)
		{
			live[i] = s_pool.allocate(uint32_t(i));
			if (!live[i])
			{
				dup++;
				continue;
			}
			/* Fresh block memory: the flag starts here. The workers
			 * below never need more slots than these, so every slot
			 * they see has had its flag set clear. */
			retro_atomic_int_init(reinterpret_cast<retro_atomic_int_t *>(&live[i]->payload[0]), 0);
			if (!claim(live[i]))
				dup++;
		}
		for (i = 0; i < LIVE; i++)
			if (live[i] && live[i]->owner != uint32_t(i))
				dup++;
		for (i = 0; i < LIVE; i++)
			if (live[i])
			{
				release(live[i]);
				s_pool.free(live[i]);
			}
		if (dup)
		{
			printf("  FAIL: %d of %d live objects were not distinct\n", dup, LIVE);
			return 1;
		}
	}

	for (i = 0; i < THREADS; i++)
		t[i] = sthread_create(worker, (void *)uintptr_t(i + 1));
	for (i = 0; i < THREADS; i++)
		sthread_join(t[i]);

	for (i = 0; i < SHARED; i++)
	{
		Obj *o = static_cast<Obj *>(retro_atomic_load_acquire_ptr(&s_shared[i]));
		if (o)
		{
			release(o);
			s_pool.free(o);
		}
	}

	if (retro_atomic_load_acquire_int(&s_fails))
	{
		printf("  FAIL: %d objects handed to two holders at once\n", retro_atomic_load_acquire_int(&s_fails));
		return 1;
	}
	printf("  ok: %d live objects distinct; %d threads x %d take/give, none handed out twice\n",
	       LIVE, THREADS, s_iters);
	return deferred_check();
}
