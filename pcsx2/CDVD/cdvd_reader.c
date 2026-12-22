/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

/* See cdvd_reader.h. C89. */
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <string/stdstring.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif

#include "cdvd_reader.h"

bool cdvd_readahead_step(cdvd_readahead_t* ra, u64 pos, u64 len)
{
	const u64  end = pos + len;
	const bool seq = pos >= ra->last && pos - ra->last <= CDVD_RA_GAP;
	ra->last = end;
	if (!seq)
		ra->next = 0;
	if (!seq || end <= ra->next)
		return false;
	ra->next = end + CDVD_RA_AHEAD / 2;
	return true;
}

#ifdef _WIN32
void cdvd_readahead_note(cdvd_readahead_t* ra, RFILE* fp, u64 pos, u64 len)
{
	/* Past the read: the read faults its own bytes in. The hint returns
	 * at once; the file's read-ahead thread does the rest. */
	if (fp && cdvd_readahead_step(ra, pos, len))
		filestream_prefetch(fp, pos + len, CDVD_RA_AHEAD);
}
#endif

/* --------------------------------------------------------------------------
 *  Read-ahead thread
 * --------------------------------------------------------------------------
 * A chunked image's chunks cost a read and a decode each (a CHD hunk, a
 * CSO frame): done by the reading thread, the emulator's, a game that
 * streams from the disc waits on every one. With a thread of its own the
 * image decodes up to CDVD_AHEAD_BYTES of chunks past where the reads go
 * while the game runs, and a read in order finds its chunk made. A CHD
 * made for PS2 has hunks of a sector or two, so that is hundreds of
 * chunks: the cache is sized to the image's chunks when it opens (twice
 * the read-ahead, so the chunks just read stay too) and indexed by chunk
 * id, a lookup with no search.
 *
 * The cache's slots are the only thing shared. A FREE or READY slot is
 * the reading thread's; it fills in a slot's chunk and publishes it
 * QUEUED (release), and from then on the slot is the read-ahead
 * thread's, which produces it and publishes it READY (release), handing
 * it back. Read-ahead goes to the thread through a ring of slot numbers
 * that only the reading thread writes and only the read-ahead thread
 * consumes; a chunk the game waits on is named in 'urgent' and made
 * before anything in the ring. A seek starts a new generation: what was
 * queued for the old place is let go (FREE) unmade. Neither side takes a
 * lock, sleeps or spins: each parks on an eventcount -- the read-ahead
 * thread for work, the reading thread only for a chunk it needs that is
 * still queued. Only the read-ahead thread calls the format's read_chunk
 * and lend_chunk once it runs. */

/* How far ahead, and the most chunks that is */
#define CDVD_AHEAD_BYTES (1024u * 1024u)
#define CDVD_AHEAD_MAX   512u

struct cdvd_read_ahead
{
#ifdef HAVE_THREADS
	sthread_t*         thread;
	retro_eventcount_t work_ec; /* queued, urgent, or stop */
	retro_eventcount_t done_ec; /* a slot left QUEUED */
	retro_atomic_int_t stop;
	retro_atomic_int_t urgent;  /* slot + 1 the game waits on, or 0 */
	retro_atomic_int_t gen;     /* the current read-ahead generation */
	retro_atomic_int_t head;    /* ring entries written (reading thread) */
	retro_atomic_int_t tail;    /* ring entries taken (read-ahead thread) */
	u32*               ring;    /* ring_mask + 1 slot numbers */
	u32                ring_mask;
#endif
	u32                mask;    /* cache_count - 1 */
	u32                depth;   /* chunks ahead */
	s64                base;    /* the chunk the reads are in */
	s64                next;    /* the next chunk to queue */
	u64                next_offset;
};

/* Makes a QUEUED slot's chunk: on the read-ahead thread, or on the
 * reading thread where there is none. */
static void slot_produce(cdvd_reader_t* r, cdvd_cache_slot_t* s)
{
	const u8* lent;
	int       amt;
	if (r->ops->lend_chunk && (amt = r->ops->lend_chunk(r, s->id, &lent)) > 0)
		s->data = lent;
	else
	{
		amt = 0;
		if (s->cap < s->length)
		{
			u8* p = (u8*)realloc(s->buf, s->length);
			if (p)
			{
				s->buf = p;
				s->cap = s->length;
			}
		}
		if (s->cap >= s->length)
			amt = r->ops->read_chunk(r, s->buf, s->id);
		s->data = s->buf;
	}
	s->size = amt > 0 ? (u32)amt : 0;
}

#ifdef HAVE_THREADS
/* (read-ahead thread) Makes, or lets go if a seek left it behind, the
 * slot n if it is still queued */
static void read_ahead_take(cdvd_reader_t* r, u32 n)
{
	struct cdvd_read_ahead* a = r->ahead;
	cdvd_cache_slot_t*      s = &r->cache[n];
	if (retro_atomic_load_acquire_int(&s->state) != CDVD_SLOT_QUEUED)
		return;
	if (s->gen != (u32)retro_atomic_load_acquire_int(&a->gen))
	{
		s->size = 0;
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_FREE);
	}
	else
	{
		slot_produce(r, s);
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_READY);
	}
	retro_eventcount_notify(&a->done_ec);
}

/* (read-ahead thread) The urgent slot if it is still queued, else -1 */
static int read_ahead_urgent(cdvd_reader_t* r)
{
	const int u = retro_atomic_load_acquire_int(&r->ahead->urgent);
	if (u > 0 && retro_atomic_load_acquire_int(&r->cache[u - 1].state) == CDVD_SLOT_QUEUED)
		return u - 1;
	return -1;
}

static void read_ahead_thread(void* data)
{
	cdvd_reader_t*          r = (cdvd_reader_t*)data;
	struct cdvd_read_ahead* a = r->ahead;
	for (;;)
	{
		const int u    = read_ahead_urgent(r);
		const int tail = retro_atomic_load_relaxed_int(&a->tail);
		int       key;
		if (u >= 0)
		{
			read_ahead_take(r, (u32)u);
			continue;
		}
		if (tail != retro_atomic_load_acquire_int(&a->head))
		{
			const u32 n = a->ring[(u32)tail & a->ring_mask];
			retro_atomic_store_release_int(&a->tail, (int)((u32)tail + 1));
			read_ahead_take(r, n);
			continue;
		}
		if (retro_atomic_load_acquire_int(&a->stop))
			break;
		key = retro_eventcount_prepare_wait(&a->work_ec);
		if (read_ahead_urgent(r) >= 0 || tail != retro_atomic_load_acquire_int(&a->head)
				|| retro_atomic_load_acquire_int(&a->stop))
		{
			retro_eventcount_cancel_wait(&a->work_ec);
			continue;
		}
		retro_eventcount_commit_wait(&a->work_ec, key);
	}
	retro_eventcount_thread_cleanup();
}
#endif

/* Starts the read-ahead thread, with a cache sized to the image's chunks
 * of length len; where it cannot (no threads, no lock-free parking, no
 * memory), the reading thread goes on making chunks itself in the
 * cache it has. */
static void read_ahead_start(cdvd_reader_t* r, u32 len)
{
#ifdef HAVE_THREADS
	struct cdvd_read_ahead* a;
	cdvd_cache_slot_t*      slots;
	u8*                     block;
	u32                     depth = CDVD_AHEAD_BYTES / len, count = CDVD_CACHE_SLOTS, i;
	if (!len)
		return;
	if (depth < 2)
		depth = 2;
	if (depth > CDVD_AHEAD_MAX)
		depth = CDVD_AHEAD_MAX;
	while (count < 2 * depth)
		count <<= 1;
	a     = (struct cdvd_read_ahead*)calloc(1, sizeof(*a));
	slots = (cdvd_cache_slot_t*)calloc(count, sizeof(*slots));
	block = (u8*)malloc((size_t)count * len);
	if (a)
		a->ring = (u32*)malloc(2 * count * sizeof(u32));
	if (!a || !slots || !block || !a->ring)
		goto fail;
	if (!retro_eventcount_init_lock_free(&a->work_ec))
		goto fail;
	if (!retro_eventcount_init_lock_free(&a->done_ec))
	{
		retro_eventcount_free(&a->work_ec);
		goto fail;
	}
	a->ring_mask = 2 * count - 1;
	a->mask      = count - 1;
	a->depth     = depth;
	a->base      = -1;
	a->next      = -1;
	retro_atomic_int_init(&a->stop, 0);
	retro_atomic_int_init(&a->urgent, 0);
	retro_atomic_int_init(&a->gen, 0);
	retro_atomic_int_init(&a->head, 0);
	retro_atomic_int_init(&a->tail, 0);
	for (i = 0; i < count; i++)
	{
		slots[i].buf = block + (size_t)i * len;
		slots[i].cap = len;
		retro_atomic_int_init(&slots[i].state, CDVD_SLOT_FREE);
	}
	r->cache       = slots;
	r->cache_count = count;
	r->cache_block = block;
	r->ahead       = a;
	if ((a->thread = sthread_create(read_ahead_thread, r)))
		return;
	r->ahead = NULL;
	retro_eventcount_free(&a->done_ec);
	retro_eventcount_free(&a->work_ec);
	/* (the big cache stays: the reading thread fills it itself) */
	free(a->ring);
	free(a);
	return;
fail:
	if (a)
		free(a->ring);
	free(a);
	free(slots);
	free(block);
#else
	(void)r;
	(void)len;
#endif
}

/* Waits for a QUEUED slot to leave QUEUED */
static void slot_wait(cdvd_reader_t* r, cdvd_cache_slot_t* s)
{
#ifdef HAVE_THREADS
	while (retro_atomic_load_acquire_int(&s->state) == CDVD_SLOT_QUEUED)
	{
		const int key = retro_eventcount_prepare_wait(&r->ahead->done_ec);
		if (retro_atomic_load_acquire_int(&s->state) != CDVD_SLOT_QUEUED)
		{
			retro_eventcount_cancel_wait(&r->ahead->done_ec);
			break;
		}
		retro_eventcount_commit_wait(&r->ahead->done_ec, key);
	}
#else
	(void)r;
	(void)s;
#endif
}

/* Stops the read-ahead thread once what is queued is made or let go; the
 * reading thread makes chunks itself after. */
static void read_ahead_stop(cdvd_reader_t* r)
{
#ifdef HAVE_THREADS
	struct cdvd_read_ahead* a = r->ahead;
	if (!a)
		return;
	retro_atomic_store_release_int(&a->stop, 1);
	retro_eventcount_notify(&a->work_ec);
	sthread_join(a->thread);
	r->ahead = NULL;
	retro_eventcount_free(&a->done_ec);
	retro_eventcount_free(&a->work_ec);
	free(a->ring);
	free(a);
#else
	(void)r;
#endif
}

/* Asks for chunk in slot s, a FREE or READY slot of the reading thread's,
 * read ahead (into the ring) or now (urgent); where there is no read-ahead
 * thread, makes it now. */
static void slot_queue(cdvd_reader_t* r, cdvd_cache_slot_t* s, const cdvd_chunk_t* chunk, int urgent)
{
	s->id     = chunk->id;
	s->offset = chunk->offset;
	s->length = chunk->length;
	s->size   = 0;
#ifdef HAVE_THREADS
	if (r->ahead)
	{
		struct cdvd_read_ahead* a = r->ahead;
		const u32               n = (u32)(s - r->cache);
		s->gen = (u32)retro_atomic_load_relaxed_int(&a->gen);
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_QUEUED);
		if (urgent)
			retro_atomic_store_release_int(&a->urgent, (int)n + 1);
		else
		{
			const u32 head = (u32)retro_atomic_load_relaxed_int(&a->head);
			a->ring[head & a->ring_mask] = n;
			retro_atomic_store_release_int(&a->head, (int)(head + 1));
		}
		retro_eventcount_notify(&a->work_ec);
		return;
	}
#else
	(void)urgent;
#endif
	slot_produce(r, s);
	retro_atomic_store_release_int(&s->state, CDVD_SLOT_READY);
}

void cdvd_reader_init(cdvd_reader_t* r, const cdvd_reader_ops_t* ops)
{
	unsigned i;
	memset(r, 0, sizeof(*r));
	r->ops         = ops;
	r->blocksize   = 2048;
	r->cache       = r->cache_inline;
	r->cache_count = CDVD_CACHE_SLOTS;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
		retro_atomic_int_init(&r->cache_inline[i].state, CDVD_SLOT_FREE);
}

void cdvd_reader_drop_cache(cdvd_reader_t* r)
{
	unsigned i;
	for (i = 0; i < r->cache_count; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		/* (the read-ahead thread is done with a slot once it leaves QUEUED) */
		if (r->ahead)
			slot_wait(r, s);
		if (!r->cache_block)
		{
			free(s->buf);
			s->buf = NULL;
			s->cap = 0;
		}
		s->data = NULL;
		s->size = 0;
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_FREE);
	}
	/* (what was read ahead went with it) */
	if (r->ahead)
	{
		r->ahead->base = -1;
		r->ahead->next = -1;
	}
}

/* Lets the read-ahead cache go, back to the small one */
static void cache_release(cdvd_reader_t* r)
{
	if (r->cache == r->cache_inline)
		return;
	free(r->cache_block);
	free(r->cache);
	r->cache_block = NULL;
	r->cache       = r->cache_inline;
	r->cache_count = CDVD_CACHE_SLOTS;
}

/* The slot asked for chunk id, made or being made; NULL if none was. */
static cdvd_cache_slot_t* cache_lookup(cdvd_reader_t* r, s64 id)
{
	unsigned i;
	if (r->cache != r->cache_inline)
	{
		cdvd_cache_slot_t* s = &r->cache[(u32)id & (r->cache_count - 1)];
		return (retro_atomic_load_acquire_int(&s->state) != CDVD_SLOT_FREE && s->id == id) ? s : NULL;
	}
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		if (retro_atomic_load_acquire_int(&s->state) != CDVD_SLOT_FREE && s->id == id)
			return s;
	}
	return NULL;
}

/* (small cache) A slot to put a chunk in: an empty one, else the least
 * recently used. */
static cdvd_cache_slot_t* cache_victim(cdvd_reader_t* r)
{
	cdvd_cache_slot_t* best = NULL;
	unsigned           i;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		if (retro_atomic_load_acquire_int(&s->state) == CDVD_SLOT_FREE)
			return s;
		if (!best || (s32)(s->used - best->used) < 0)
			best = s;
	}
	return best;
}

/* The chunk's slot, made: found, or asked for and waited on. NULL when
 * the format could not make it (the slot is let go: the next read tries
 * again). */
static cdvd_cache_slot_t* cache_get(cdvd_reader_t* r, const cdvd_chunk_t* chunk)
{
	cdvd_cache_slot_t* s;
	if (r->cache == r->cache_inline)
	{
		/* (no read-ahead thread: nothing here is ever left QUEUED) */
		if (!(s = cache_lookup(r, chunk->id)))
			slot_queue(r, (s = cache_victim(r)), chunk, 1);
	}
	else
	{
		/* Its place in the cache: made, being made (waited on, made
		 * first), or another chunk's (replaced, once that one has left
		 * QUEUED -- made, or let go by a seek). */
		s = &r->cache[(u32)chunk->id & (r->cache_count - 1)];
		for (;;)
		{
			const int st = retro_atomic_load_acquire_int(&s->state);
			if (st == CDVD_SLOT_READY && s->id == chunk->id)
				break;
			if (st == CDVD_SLOT_QUEUED)
			{
#ifdef HAVE_THREADS
				if (r->ahead)
				{
					retro_atomic_store_release_int(&r->ahead->urgent, (int)(s - r->cache) + 1);
					retro_eventcount_notify(&r->ahead->work_ec);
				}
#endif
				slot_wait(r, s);
				continue;
			}
			slot_queue(r, s, chunk, 1);
		}
#ifdef HAVE_THREADS
		if (r->ahead)
			retro_atomic_store_relaxed_int(&r->ahead->urgent, 0);
#endif
	}
	if (!s->size)
	{
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_FREE);
		return NULL;
	}
	s->used = ++r->clock;
	return s;
}

/* With a read-ahead thread: keeps the next depth chunks after cur asked
 * for. A read outside where the reads were going is a seek: what was
 * queued for the old place is let go. */
static void cache_read_ahead(cdvd_reader_t* r, const cdvd_cache_slot_t* cur)
{
#ifdef HAVE_THREADS
	struct cdvd_read_ahead* a = r->ahead;
	const s64               last = cur->id + (s64)(a ? a->depth : 0);
	if (!a || a->base == cur->id)
		return;
	if (a->next < 0 || cur->id < a->base || cur->id > a->next)
	{
		retro_atomic_store_release_int(&a->gen,
				(int)((u32)retro_atomic_load_relaxed_int(&a->gen) + 1));
		a->next = -1;
	}
	a->base = cur->id;
	if (a->next <= cur->id)
	{
		a->next        = cur->id + 1;
		a->next_offset = cur->offset + cur->length;
	}
	while (a->next <= last)
	{
		const cdvd_chunk_t chunk = r->ops->chunk_for_offset(r, a->next_offset);
		cdvd_cache_slot_t* v;
		int                st;
		if (chunk.id < 0 || !chunk.length)
			break;
		if (!cache_lookup(r, chunk.id))
		{
			const u32 head = (u32)retro_atomic_load_relaxed_int(&a->head);
			v  = &r->cache[(u32)chunk.id & a->mask];
			st = retro_atomic_load_acquire_int(&v->state);
			/* (its place still queued for a chunk a seek left behind, or
			 * the ring full: the next chunk the reads move into goes on) */
			if (st == CDVD_SLOT_QUEUED || v == cur
					|| head - (u32)retro_atomic_load_acquire_int(&a->tail) > a->ring_mask)
				break;
			slot_queue(r, v, &chunk, 0);
		}
		a->next        = chunk.id + 1;
		a->next_offset = chunk.offset + chunk.length;
	}
#else
	(void)r;
	(void)cur;
#endif
}

/* len bytes from offset, where they lie in one chunk; NULL otherwise. */
static const u8* chunked_span(cdvd_reader_t* r, u64 offset, u32 len)
{
	const cdvd_chunk_t chunk = r->ops->chunk_for_offset(r, offset);
	cdvd_cache_slot_t* s;
	if (chunk.id < 0 || offset + len > chunk.offset + chunk.length)
		return NULL;
	if (!(s = cache_get(r, &chunk)) || offset + len > s->offset + s->size)
		return NULL;
	cache_read_ahead(r, s);
	return s->data + (u32)(offset - s->offset);
}

/* Copies up to len bytes from offset chunk by chunk, for a span that
 * crosses chunks or runs past the end. Returns the bytes copied, or -1. */
static int chunked_copy(cdvd_reader_t* r, u8* dst, u64 offset, u32 len)
{
	u32 done = 0;
	while (done < len)
	{
		const cdvd_chunk_t chunk = r->ops->chunk_for_offset(r, offset);
		cdvd_cache_slot_t* s;
		u32                at, n;
		if (chunk.id < 0)
			break;
		if (!(s = cache_get(r, &chunk)))
			return -1;
		cache_read_ahead(r, s);
		at = (u32)(offset - s->offset);
		if (at >= s->size)
			break;
		n = s->size - at;
		if (n > len - done)
			n = len - done;
		memcpy(dst + done, s->data + at, n);
		done   += n;
		offset += n;
	}
	return (int)done;
}

const u8* cdvd_reader_lend(cdvd_reader_t* r, u32 sector)
{
	const u32 stride = r->internal_block_size ? r->internal_block_size : r->blocksize;
	const u64 offset = (u64)sector * stride + r->dataoffset;

	if (r->direct)
	{
		if (offset + r->blocksize > r->direct_size)
			return NULL;
		cdvd_readahead_note(&r->direct_ra, r->direct_file, offset, r->blocksize);
		return r->direct + offset;
	}
	return chunked_span(r, offset, r->blocksize);
}

int cdvd_reader_read(cdvd_reader_t* r, void* dst, u32 sector, u32 count)
{
	const u32 stride = r->internal_block_size ? r->internal_block_size : r->blocksize;
	u8*       out    = (u8*)dst;
	u32       i;

	for (i = 0; i < count; i++)
	{
		const u64 offset = (u64)(sector + i) * stride + r->dataoffset;
		const u8* p      = cdvd_reader_lend(r, sector + i);
		if (p)
			memcpy(out, p, r->blocksize);
		else
		{
			/* Split across chunks, or the end of the image. */
			int n;
			if (r->direct)
			{
				n = 0;
				if (offset < r->direct_size)
				{
					n = (int)(r->direct_size - offset);
					memcpy(out, r->direct + offset, (size_t)n);
				}
			}
			else if ((n = chunked_copy(r, out, offset, r->blocksize)) < 0)
				return -1;
			if ((u32)n < r->blocksize)
				return (int)(out - (u8*)dst) + n;
		}
		out += r->blocksize;
	}
	return (int)(out - (u8*)dst);
}

cdvd_reader_t* cdvd_reader_open(const char* path,
		const char* gz_index_template, const char* data_root)
{
	const char*    ext = path_get_extension(path);
	cdvd_reader_t* r;

	if (string_is_equal_noncase(ext, "chd"))
		r = cdvd_chd_new();
	else if (string_is_equal_noncase(ext, "cso") || string_is_equal_noncase(ext, "zso"))
		r = cdvd_cso_new();
	else if (string_is_equal_noncase(ext, "gz"))
		r = cdvd_gz_new(gz_index_template, data_root);
	else
		r = cdvd_flat_new();
	if (!r)
		return NULL;
	if (!r->ops->open(r, path))
	{
		cdvd_reader_free(r);
		return NULL;
	}
	/* A chunked image's cache, made whole now: a read during play then
	 * allocates nothing. The first chunk is as long as any. The formats
	 * whose chunks cost a decode, and whose chunk map is fixed once open
	 * (read from any thread), CHD and CSO/ZSO, get the read-ahead cache;
	 * the rest, or where that cannot start, the small one. */
	if (!r->direct)
	{
		const cdvd_chunk_t first = r->ops->chunk_for_offset(r, 0);
		unsigned           i;
		if (first.id >= 0 && (string_is_equal_noncase(ext, "chd")
				|| string_is_equal_noncase(ext, "cso") || string_is_equal_noncase(ext, "zso")))
			read_ahead_start(r, first.length);
		for (i = 0; first.id >= 0 && !r->cache_block && i < CDVD_CACHE_SLOTS; i++)
		{
			if (!(r->cache[i].buf = (u8*)malloc(first.length)))
			{
				cdvd_reader_free(r);
				return NULL;
			}
			r->cache[i].cap = first.length;
		}
	}
	return r;
}

void cdvd_reader_free(cdvd_reader_t* r)
{
	if (!r)
		return;
	/* (the format is the read-ahead thread's until it stops) */
	read_ahead_stop(r);
	r->ops->close(r);
	cdvd_reader_drop_cache(r);
	cache_release(r);
	free(r);
}
