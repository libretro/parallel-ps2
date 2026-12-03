/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef VIF_HASHBUCKET_H
#define VIF_HASHBUCKET_H

#include <string.h>
#include <memalign.h>
#include <retro_inline.h>

#include "../common/Pcsx2Defs.h"

#if defined(_MSC_VER)
#define VIF_HASH_INLINE __forceinline
#elif defined(__GNUC__)
#define VIF_HASH_INLINE __inline__ __attribute__((always_inline))
#else
#define VIF_HASH_INLINE
#endif

/* nVifBlock - ordered for hashing; the 'num' and 'upkType' fields select
 * the bucket. The two views alias on purpose: the dynarec builds
 * hash_key/key0/key1 as packed words and reads the individual fields back
 * through 'f'.
 * Warning: the field order is baked into the newVifDynaRec code. */
typedef union nVifBlock
{
	struct
	{
		u8 num;          /* [00] Num Field */
		u8 upkType;      /* [01] Unpack Type [usn1:mask1:upk*4] */
		u16 length;      /* [02] Extra: pre computed Length */
		u32 mask;        /* [04] Mask Field */
		u8 mode;         /* [08] Mode Field */
		u8 aligned;      /* [09] Packet Alignment */
		u8 cl;           /* [10] CL Field */
		u8 wl;           /* [11] WL Field */
		u32 startOffset; /* [12] +1-biased offset of RecGen code in the rec reserve; 0 = empty cell */
	} f;

	struct
	{
		u16 hash_key;
		u16 _pad0;
		u32 key0;
		u32 key1;
		u32 value;
	} k;
} nVifBlock; /* 16 bytes -- 4 entries per 64B cache line during chain walks. */

/* 0x10000 buckets: the full [upkType*8:num*8] space, so the hashed key is
 * a plain 16-bit move and the bucket never needs a masking 'and'. */
#define VIF_HASH_SIZE 0x10000

/* A hash container built around nVifBlock: the bucket index is simply the
 * first two bytes of the block, so the most diverse data sits first in
 * the struct. Buckets are sentinel-terminated flat chains. An empty
 * bucket points at 'empty', the one all-zero sentinel every empty bucket
 * shares; it is never written. A bucket gets a chain of its own on its
 * first add, from the pool made at the first reset: a chain of n entries
 * (its sentinel included) has room for the next power of two, and moves
 * to one twice that when full; a reset empties the pool whole. */
#define VIF_HASH_POOL 0x20000 /* entries: 2 MB */
/* The cache starts over when the pool has less than this left */
#define VIF_HASH_POOL_SLACK 0x1000

typedef struct
{
	nVifBlock* bucket[VIF_HASH_SIZE];
	nVifBlock empty;
	nVifBlock* pool;
	u32 pool_used;
} vif_hash_bucket_t;

/* The empty-cell sentinel must be tested before the key compare: it is
 * all-zero, so an all-zero key query (doMask=0 makes key0==0; key1==0
 * with mode/aligned/cl/wl all zero, e.g. STCYCL cl=0 wl=0) would
 * otherwise match the sentinel itself and hand the caller a block with
 * no code behind it.
 *
 * The caller passes key0|key1 packed into one 8-byte word, built in a
 * register from values it already holds; each chain entry is compared
 * with a single 8-byte load at +4, which stays inside the 16-byte entry
 * and its cache line on every supported target. */
static VIF_HASH_INLINE nVifBlock* vif_hash_find(vif_hash_bucket_t* h, u32 hash_key, u64 key)
{
	nVifBlock* chainpos = h->bucket[hash_key];
	for (;;)
	{
		u64 ckey;
		if (chainpos->f.startOffset == 0)
			return NULL;
		memcpy(&ckey, &chainpos->k.key0, sizeof(ckey));
		if (ckey == key)
			return chainpos;
		chainpos++;
	}
}

static VIF_HASH_INLINE u32 vif_hash_bucket_size(vif_hash_bucket_t* h, u32 hash_key)
{
	const nVifBlock* chainpos = h->bucket[hash_key];
	u32 size = 0;
	while (chainpos->f.startOffset != 0)
	{
		size++;
		chainpos++;
	}
	return size;
}

/* Room a chain of n entries has: the next power of two, 4 at least (a
 * 64-byte line). */
static INLINE u32 vif_hash_room(u32 n)
{
	u32 r = 4;
	while (r < n)
		r <<= 1;
	return r;
}

/* Adds q; when the pool has no room left it is not kept, and the caller,
 * seeing vif_hash_low, starts the cache over before its next compile. */
static void vif_hash_add(vif_hash_bucket_t* h, const nVifBlock* q)
{
	u32 b    = q->k.hash_key;
	u32 size = vif_hash_bucket_size(h, b);

	if (h->bucket[b] == &h->empty || size + 2 > vif_hash_room(size + 1))
	{
		const u32 room = vif_hash_room(size + 2);
		nVifBlock* chain;
		if (!h->pool || h->pool_used + room > VIF_HASH_POOL)
			return;
		chain = h->pool + h->pool_used;
		h->pool_used += room;
		/* The shared sentinel is not the bucket's own: nothing to carry */
		if (h->bucket[b] != &h->empty)
			memcpy(chain, h->bucket[b], sizeof(nVifBlock) * size);
		h->bucket[b] = chain;
	}
	/* Replace the sentinel with the new block and lay a fresh sentinel. */
	memcpy(&h->bucket[b][size], q, sizeof(nVifBlock));
	size++;
	memset(&h->bucket[b][size], 0, sizeof(nVifBlock));
}

static INLINE int vif_hash_low(const vif_hash_bucket_t* h)
{
	return h->pool_used + VIF_HASH_POOL_SLACK > VIF_HASH_POOL;
}

/* Frees the pool; the buckets are left NULL, for a release. */
static void vif_hash_clear(vif_hash_bucket_t* h)
{
	int i;
	for (i = 0; i < VIF_HASH_SIZE; i++)
		h->bucket[i] = NULL;
	memalign_free(h->pool);
	h->pool      = NULL;
	h->pool_used = 0;
}

/* Every bucket empty, pointing at the shared sentinel, and the pool with
 * them; the first reset, at boot, makes the pool. */
static void vif_hash_reset(vif_hash_bucket_t* h)
{
	int i;
	memset(&h->empty, 0, sizeof(h->empty));
	for (i = 0; i < VIF_HASH_SIZE; i++)
		h->bucket[i] = &h->empty;
	if (!h->pool)
		h->pool = (nVifBlock*)memalign_alloc(64, sizeof(nVifBlock) * VIF_HASH_POOL);
	h->pool_used = 0;
}

#endif /* VIF_HASHBUCKET_H */
