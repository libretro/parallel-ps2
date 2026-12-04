/* GSTCHashCache against a model, built as C89.
 *
 * Random lookups take references on entries (inserting the ones missing,
 * each with a texture of its own), random releases give them back, and
 * once a frame the cache ages. Checked after each ageing, against what
 * the model held before it:
 *  - an entry in use (refcount > 0) never ages and never goes;
 *  - an unused one goes once older than GS_TC_HASH_MAX_AGE frames;
 *  - past GS_TC_HASH_MAX_COUNT entries or GS_TC_HASH_MAX_BYTES bytes, the
 *    oldest unused go first (none kept older than one purged), and only
 *    until back under both (the last one purged was needed);
 *  - memory_usage is the bytes of the textures held, an 8-bit one a byte
 *    a texel and the rest four;
 *  - a texture is recycled once, when its entry goes or the cache is
 *    cleared, never while held; an insert under a key already there
 *    changes nothing, the texture offered staying the caller's.
 * And entries stay where they were made: a source holds one by address. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/Renderers/HW/GSTCHashCache.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureFormat.h"

#define KEYS   1500
#define FRAMES 2000
#define OPS    50
#define TEXES  (FRAMES * OPS)

/* The device: recycle counts what it is given (a texture's index is in
 * its m_ops, which nothing here reads) */
gs_device* g_gs_device_c;
static unsigned char s_recycled[TEXES + 1];
extern const gs_texture_ops gs_test_lookup_ops;
void lookup_recycled(gs_texture* t);
int run_lookup(void);
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	(void)dev;
	if (t->m_ops == &gs_test_lookup_ops)
		lookup_recycled(t);
	else if (s_recycled[(size_t)t->m_ops] < 255)
		s_recycled[(size_t)t->m_ops]++;
}

static gs_node_pool_t s_nodes = GS_NODE_POOL_INIT(
	GS_STABLE_MAP_NODE_SIZE(sizeof(gs_tc_hash_key), sizeof(gs_tc_hash_entry)), 16);

static gs_texture s_tex[TEXES + 1]; /* the last, the spare an insert offers */
static gs_tc_hash_key s_key[KEYS];
static unsigned s_next_tex;
static int s_big; /* this phase's new textures include large ones */

typedef struct model
{
	int in;
	gs_tc_hash_entry* at;
	unsigned refs;
	unsigned age;
	unsigned tex;
} model;
static model s_m[KEYS];
static model s_pre[KEYS];

static int s_fails;
static unsigned s_count_purges, s_byte_purges, s_age_outs, s_inserts, s_hits, s_max_count;
static unsigned long s_rng = 777;

#define CHECK(c, what) do { if (!(c)) { if (s_fails++ < 10) printf("  FAIL: %s\n", what); } } while (0)

static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 1103515245UL + 12345UL;
	return (unsigned)((s_rng >> 16) & 0x7fffffffUL) % n;
}

static u64 bytes_of(unsigned t)
{
	return (u64)s_tex[t].m_size.x * (u64)s_tex[t].m_size.y * (s_tex[t].m_format == GS_TEX_UNORM8 ? 1u : 4u);
}

static void totals(const model* m, size_t* count, u64* bytes)
{
	unsigned k;
	*count = 0;
	*bytes = 0;
	for (k = 0; k < KEYS; k++)
		if (m[k].in)
		{
			(*count)++;
			*bytes += bytes_of(m[k].tex);
		}
}

static void lookup(gs_tc_hash_cache* c, unsigned k)
{
	const GSAlphaMinMax mm = {0, 255};
	gs_tc_hash_entry* e = gs_tc_hash_find(c, &s_key[k]);
	int inserted;
	unsigned t;

	CHECK(!e == !s_m[k].in, "find agrees with the model");
	if (s_m[k].in)
	{
		const u64 before = c->memory_usage;
		CHECK(e == s_m[k].at, "an entry stays where it was made");
		/* the same key again: the entry as it was, the spare not taken */
		CHECK(gs_tc_hash_insert(c, &s_key[k], (GS_TC_TEX*)&s_tex[TEXES], &mm, false, &inserted) == e && !inserted,
			"an insert under a key there returns that entry");
		CHECK(e->texture == (GS_TC_TEX*)&s_tex[s_m[k].tex] && e->refcount == s_m[k].refs
			&& e->valid_alpha_minmax && c->memory_usage == before, "an insert under a key there changes nothing");
		e->refcount++;
		s_m[k].refs++;
		s_hits++;
		return;
	}
	if (s_next_tex >= TEXES)
		return;
	t = s_next_tex++;
	{
		/* mostly small, in some phases a few 1024x1024 (4 MB); some 8-bit */
		const unsigned r = rnd(100);
		s_tex[t].m_size.x = s_big && r < 4 ? 1024 : r < 20 ? 128 : 32;
		s_tex[t].m_size.y = s_tex[t].m_size.x;
		s_tex[t].m_format = r >= 10 && r < 30 ? GS_TEX_UNORM8 : GS_TEX_COLOR;
	}
	e = gs_tc_hash_insert(c, &s_key[k], (GS_TC_TEX*)&s_tex[t], &mm, true, &inserted);
	CHECK(e && inserted, "a new key inserts");
	if (!e)
		return;
	CHECK(e->refcount == 1 && e->age == 0 && e->texture == (GS_TC_TEX*)&s_tex[t], "a new entry holds its texture once");
	s_m[k].in = 1;
	s_m[k].at = e;
	s_m[k].refs = 1;
	s_m[k].age = 0;
	s_m[k].tex = t;
	s_inserts++;
}

static void release(unsigned k)
{
	gs_tc_hash_release(s_m[k].at);
	if (--s_m[k].refs == 0)
		s_m[k].age = 0;
	CHECK(s_m[k].at->refcount == s_m[k].refs && (s_m[k].refs || s_m[k].at->age == 0),
		"the last release starts the entry's age");
}

/* After gs_tc_hash_age: the model brought to what the cache kept, and
 * that checked against the rule from what it held before (s_pre). */
static void check_age(gs_tc_hash_cache* c)
{
	size_t count, purged = 0;
	u64 bytes;
	unsigned k, youngest = KEYS;
	unsigned oldest_kept = 0;
	int any_kept = 0;

	for (k = 0; k < KEYS; k++)
	{
		model* const m = &s_m[k];
		gs_tc_hash_entry* const e = gs_tc_hash_find(c, &s_key[k]);
		if (!s_pre[k].in)
		{
			CHECK(!e, "no entry appears");
			continue;
		}
		if (s_pre[k].refs)
		{
			CHECK(e == m->at && e->age == s_pre[k].age, "an entry in use neither ages nor goes");
			continue;
		}
		m->age = s_pre[k].age + 1;
		if (m->age > GS_TC_HASH_MAX_AGE)
		{
			CHECK(!e, "an unused entry goes past the age");
			m->in = 0;
			s_age_outs++;
			continue;
		}
		if (e)
		{
			CHECK(e == m->at && e->age == m->age, "a kept entry ages by one");
			if (!any_kept || m->age > oldest_kept)
				oldest_kept = m->age;
			any_kept = 1;
			continue;
		}
		/* purged */
		m->in = 0;
		purged++;
		if (youngest == KEYS || m->age < s_m[youngest].age)
			youngest = k;
	}

	totals(s_m, &count, &bytes);
	CHECK(GS_STABLE_MAP_COUNT(&c->map) == count, "the cache holds what the model does");
	CHECK(c->memory_usage == bytes, "memory_usage is the bytes held");
	if (count > s_max_count)
		s_max_count = (unsigned)count;
	if (any_kept)
		CHECK(count <= GS_TC_HASH_MAX_COUNT && bytes <= GS_TC_HASH_MAX_BYTES,
			"an unused entry is kept only under both bounds");
	if (purged)
	{
		/* oldest first, and no more than needed: with the youngest one
		 * purged back, the cache would be over a bound (of equal ages,
		 * any of them may have been the last) */
		int needed = 0;
		CHECK(!any_kept || oldest_kept <= s_m[youngest].age, "the oldest unused go first");
		for (k = 0; k < KEYS; k++)
			if (s_pre[k].in && !s_pre[k].refs && !s_m[k].in && s_pre[k].age + 1 == s_m[youngest].age
				&& s_m[k].age <= GS_TC_HASH_MAX_AGE
				&& (count + 1 > GS_TC_HASH_MAX_COUNT || bytes + bytes_of(s_m[k].tex) > GS_TC_HASH_MAX_BYTES))
				needed = 1;
		CHECK(needed, "a purge stops once under both bounds");
		if (count + 1 > GS_TC_HASH_MAX_COUNT)
			s_count_purges++;
		else
			s_byte_purges++;
	}
	for (k = 0; k < KEYS; k++)
		if (s_pre[k].in && !s_m[k].in)
			CHECK(s_recycled[s_pre[k].tex] == 1, "a texture is recycled once its entry goes");
}

int main(void)
{
	gs_tc_hash_cache c;
	unsigned k, f, i;

	for (k = 0; k < KEYS; k++)
	{
		memset(&s_key[k], 0, sizeof(s_key[k]));
		s_key[k].TEX0Hash = (u64)k * 0x9e3779b97f4a7c15ull;
		s_key[k].CLUTHash = k & 3;
		s_key[k].region_width = k;
	}
	for (i = 0; i <= TEXES; i++)
	{
		s_tex[i].m_ops = (const gs_texture_ops*)(size_t)i;
		s_tex[i].m_size.x = s_tex[i].m_size.y = 16;
		s_tex[i].m_format = GS_TEX_COLOR;
	}

	gs_node_pool_reserve(&s_nodes, 1024);
	gs_tc_hash_init(&c, &s_nodes, KEYS);
	for (f = 0; f < FRAMES; f++)
	{
		/* a working set drifting through the keys, in phases: a small
		 * one (entries left unused age out), a wide one (past the count),
		 * one of some large textures (past the bytes) */
		const unsigned phase = (f / 150) % 3;
		const unsigned window = phase == 0 ? 200 : phase == 1 ? KEYS - 100 : 500;
		const unsigned base = (f * 7) % KEYS;
		const unsigned ops = f % 97 < 10 ? OPS * 3 / 2 : OPS;
		s_big = phase == 2;
		for (i = 0; i < ops; i++)
		{
			if (rnd(2))
				lookup(&c, (base + rnd(window)) % KEYS);
			else
				for (k = 0; k < 8; k++)
				{
					const unsigned r = rnd(KEYS);
					if (s_m[r].in && s_m[r].refs)
					{
						release(r);
						break;
					}
				}
		}
		memcpy(s_pre, s_m, sizeof(s_m));
		gs_tc_hash_age(&c);
		check_age(&c);
	}
	for (k = 0; k < KEYS; k++)
		if (s_m[k].in)
			CHECK(s_recycled[s_m[k].tex] == 0, "a texture held is not recycled");

	gs_tc_hash_clear(&c);
	CHECK(GS_STABLE_MAP_COUNT(&c.map) == 0 && c.memory_usage == 0, "a clear leaves nothing");
	for (k = 0; k < KEYS; k++)
		if (s_m[k].in)
			CHECK(s_recycled[s_m[k].tex] == 1, "a clear recycles every texture held");
	CHECK(s_recycled[TEXES] == 0, "a texture offered under a key there stays the caller's");
	gs_tc_hash_free(&c);

	/* every kind of frame met, or the test proves little */
	CHECK(s_count_purges > 0, "the count bound was reached");
	CHECK(s_byte_purges > 0, "the byte bound was reached");
	CHECK(s_age_outs > 0, "entries aged out");
	printf("  %u inserts, %u hits, %u aged out, %u purges by count and %u by bytes, at most %u entries\n",
		s_inserts, s_hits, s_age_outs, s_count_purges, s_byte_purges, s_max_count);
	gs_node_pools_release();
	s_fails += run_lookup();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
