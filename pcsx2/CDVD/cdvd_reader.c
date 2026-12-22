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
 * image decodes the next few chunks past where the reads go while the
 * game runs, and a read in order finds its chunk made.
 *
 * The cache's slots are the only thing shared. A FREE or READY slot is
 * the reading thread's; it fills in a slot's chunk, id and order and
 * publishes it QUEUED (release), and from then on the slot is the read-
 * ahead thread's, which produces it and publishes it READY (release),
 * handing it back. Neither side takes a lock, sleeps or spins: each parks
 * on an eventcount -- the read-ahead thread for work, the reading thread
 * only for a chunk it needs that is still being made. The read-ahead
 * thread produces the oldest request first, so a demand read queued
 * behind read-ahead waits for no more than what was asked before it.
 * Only it calls the format's read_chunk and lend_chunk once it runs. */

/* How far ahead: this many bytes of chunks, at least 2 and at most
 * CDVD_AHEAD_MAX of them -- the rest of the cache stays for other
 * streams. */
#define CDVD_AHEAD_BYTES (128u * 1024u)
#define CDVD_AHEAD_MAX   6

struct cdvd_read_ahead
{
#ifdef HAVE_THREADS
	sthread_t*         thread;
	retro_eventcount_t work_ec; /* a slot was queued, or stop was set */
	retro_eventcount_t done_ec; /* a slot came READY */
	retro_atomic_int_t stop;
#endif
	s64                from; /* the chunk the last read-ahead went from */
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

/* The oldest QUEUED slot, or NULL */
static cdvd_cache_slot_t* read_ahead_next(cdvd_reader_t* r)
{
	cdvd_cache_slot_t* best = NULL;
	unsigned           i;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		if (retro_atomic_load_acquire_int(&s->state) == CDVD_SLOT_QUEUED
				&& (!best || (s32)(s->seq - best->seq) < 0))
			best = s;
	}
	return best;
}

#ifdef HAVE_THREADS
static void read_ahead_thread(void* data)
{
	cdvd_reader_t*          r = (cdvd_reader_t*)data;
	struct cdvd_read_ahead* a = r->ahead;
	for (;;)
	{
		cdvd_cache_slot_t* s = read_ahead_next(r);
		int                key;
		if (s)
		{
			slot_produce(r, s);
			retro_atomic_store_release_int(&s->state, CDVD_SLOT_READY);
			retro_eventcount_notify(&a->done_ec);
			continue;
		}
		if (retro_atomic_load_acquire_int(&a->stop))
			break;
		key = retro_eventcount_prepare_wait(&a->work_ec);
		if (read_ahead_next(r) || retro_atomic_load_acquire_int(&a->stop))
		{
			retro_eventcount_cancel_wait(&a->work_ec);
			continue;
		}
		retro_eventcount_commit_wait(&a->work_ec, key);
	}
	retro_eventcount_thread_cleanup();
}
#endif

/* Starts the read-ahead thread; where it cannot (no threads, or no
 * lock-free parking here), the reading thread goes on making chunks
 * itself. */
static void read_ahead_start(cdvd_reader_t* r)
{
#ifdef HAVE_THREADS
	struct cdvd_read_ahead* a = (struct cdvd_read_ahead*)calloc(1, sizeof(*a));
	if (!a)
		return;
	a->from = -1;
	retro_atomic_int_init(&a->stop, 0);
	if (!retro_eventcount_init_lock_free(&a->work_ec))
	{
		free(a);
		return;
	}
	if (!retro_eventcount_init_lock_free(&a->done_ec))
	{
		retro_eventcount_free(&a->work_ec);
		free(a);
		return;
	}
	r->ahead = a;
	if (!(a->thread = sthread_create(read_ahead_thread, r)))
	{
		r->ahead = NULL;
		retro_eventcount_free(&a->done_ec);
		retro_eventcount_free(&a->work_ec);
		free(a);
	}
#else
	(void)r;
#endif
}

/* Waits for a QUEUED slot to come READY */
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

/* Stops the read-ahead thread once what is queued is made; the reading
 * thread makes chunks itself after. */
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
	free(a);
#else
	(void)r;
#endif
}

/* Asks for chunk in slot s, a FREE or READY slot of the reading thread's;
 * where there is no read-ahead thread, makes it now. */
static void slot_queue(cdvd_reader_t* r, cdvd_cache_slot_t* s, const cdvd_chunk_t* chunk)
{
	s->id     = chunk->id;
	s->offset = chunk->offset;
	s->length = chunk->length;
	s->seq    = ++r->req_seq;
	s->size   = 0;
#ifdef HAVE_THREADS
	if (r->ahead)
	{
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_QUEUED);
		retro_eventcount_notify(&r->ahead->work_ec);
		return;
	}
#endif
	slot_produce(r, s);
	retro_atomic_store_release_int(&s->state, CDVD_SLOT_READY);
}

void cdvd_reader_init(cdvd_reader_t* r, const cdvd_reader_ops_t* ops)
{
	unsigned i;
	memset(r, 0, sizeof(*r));
	r->ops       = ops;
	r->blocksize = 2048;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
		retro_atomic_int_init(&r->cache[i].state, CDVD_SLOT_FREE);
}

void cdvd_reader_drop_cache(cdvd_reader_t* r)
{
	unsigned i;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		/* (the read-ahead thread is done with a slot once it is READY) */
		if (r->ahead)
			slot_wait(r, s);
		free(s->buf);
		s->buf  = NULL;
		s->data = NULL;
		s->size = 0;
		s->cap  = 0;
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_FREE);
	}
}

/* The slot asked for the chunk offset lies in, made or being made; NULL
 * if none was. */
static cdvd_cache_slot_t* cache_lookup(cdvd_reader_t* r, u64 offset)
{
	unsigned i;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s = &r->cache[i];
		if (retro_atomic_load_acquire_int(&s->state) != CDVD_SLOT_FREE
				&& offset >= s->offset && offset - s->offset < s->length)
			return s;
	}
	return NULL;
}

/* A slot of the reading thread's to put a chunk in: an empty one, else
 * the least recently used, never keep; NULL when every other one is
 * being made. */
static cdvd_cache_slot_t* cache_victim(cdvd_reader_t* r, const cdvd_cache_slot_t* keep)
{
	cdvd_cache_slot_t* best = NULL;
	unsigned           i;
	for (i = 0; i < CDVD_CACHE_SLOTS; i++)
	{
		cdvd_cache_slot_t* s  = &r->cache[i];
		const int          st = retro_atomic_load_acquire_int(&s->state);
		if (st == CDVD_SLOT_QUEUED || s == keep)
			continue;
		if (st == CDVD_SLOT_FREE)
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
	cdvd_cache_slot_t* s = cache_lookup(r, chunk->offset);
	if (!s)
	{
		/* (every slot being made ahead: wait for the oldest) */
		while (!(s = cache_victim(r, NULL)))
		{
			cdvd_cache_slot_t* q = read_ahead_next(r);
			if (!q)
				return NULL;
			slot_wait(r, q);
		}
		slot_queue(r, s, chunk);
	}
	slot_wait(r, s);
	if (!s->size)
	{
		retro_atomic_store_release_int(&s->state, CDVD_SLOT_FREE);
		return NULL;
	}
	s->used = ++r->clock;
	return s;
}

/* With a read-ahead thread, the chunks after cur asked for -- once per
 * chunk the reads move into. */
static void cache_read_ahead(cdvd_reader_t* r, const cdvd_cache_slot_t* cur)
{
	u64      next;
	unsigned k, depth;
	if (!r->ahead || r->ahead->from == cur->id || !cur->length)
		return;
	r->ahead->from = cur->id;
	depth = CDVD_AHEAD_BYTES / cur->length;
	if (depth < 2)
		depth = 2;
	if (depth > CDVD_AHEAD_MAX)
		depth = CDVD_AHEAD_MAX;
	next = cur->offset + cur->length;
	for (k = 0; k < depth; k++)
	{
		const cdvd_chunk_t chunk = r->ops->chunk_for_offset(r, next);
		cdvd_cache_slot_t* v;
		if (chunk.id < 0 || !chunk.length)
			break;
		next = chunk.offset + chunk.length;
		if (cache_lookup(r, chunk.offset))
			continue;
		if (!(v = cache_victim(r, cur)))
			break;
		slot_queue(r, v, &chunk);
		/* as recent as cur: not the next victim of its own run */
		v->used = r->clock;
	}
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
	 * allocates nothing. The first chunk is as long as any. */
	if (!r->direct)
	{
		const cdvd_chunk_t first = r->ops->chunk_for_offset(r, 0);
		unsigned           i;
		for (i = 0; first.id >= 0 && i < CDVD_CACHE_SLOTS; i++)
		{
			if (!(r->cache[i].buf = (u8*)malloc(first.length)))
			{
				cdvd_reader_free(r);
				return NULL;
			}
			r->cache[i].cap = first.length;
		}
		/* The formats whose chunks cost a decode, and whose chunk map is
		 * fixed once open (read from any thread): CHD and CSO/ZSO. */
		if (first.id >= 0 && (string_is_equal_noncase(ext, "chd")
				|| string_is_equal_noncase(ext, "cso") || string_is_equal_noncase(ext, "zso")))
			read_ahead_start(r);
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
	free(r);
}
