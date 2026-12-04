/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2020  PCSX2 Dev Team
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

#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "ATA.h"

/* ---- Write queue ---------------------------------------------------- */

/* The C lowering of DEV9's SimpleQueue<T>: one producer, one consumer,
 * a sentinel node always at head. The producer swaps a fresh sentinel
 * into head and fills in the old one; the ready flag publishes the
 * fill to the consumer. */

/* ---- Return lists --------------------------------------------------- */

static void ata_return_list_init(ata_return_list_t* l, ata_return_elem_t* sentinel)
{
	sentinel->next = NULL;
	retro_atomic_int_init(&sentinel->ready, 0);
	l->tail = sentinel;
	retro_atomic_ptr_init(&l->head, sentinel);
	retro_atomic_store_release_ptr(&l->head, sentinel);
}

/* The putting thread's (IO): e becomes the sentinel, the one before it
 * can be taken. */
static void ata_return_list_put(ata_return_list_t* l, ata_return_elem_t* e)
{
	ata_return_elem_t* old;
	e->next = NULL;
	retro_atomic_store_release_int(&e->ready, 0);
	old = (ata_return_elem_t*)retro_atomic_exchange_ptr(&l->head, e);
	old->next = e;
	retro_atomic_store_release_int(&old->ready, 1);
}

/* The taking thread's (EE): an element put back, or NULL. */
static ata_return_elem_t* ata_return_list_take(ata_return_list_t* l)
{
	ata_return_elem_t* t = l->tail;
	if (!retro_atomic_load_acquire_int(&t->ready))
		return NULL;
	l->tail = t->next;
	return t;
}

/* Every element left, the sentinel too, freed (no other thread runs). */
static void ata_return_list_free(ata_return_list_t* l)
{
	ata_return_elem_t* e = l->tail;
	while (e)
	{
		ata_return_elem_t* next = e->next;
		free(e);
		e = next;
	}
	l->tail = NULL;
	retro_atomic_store_release_ptr(&l->head, NULL);
}

/* ---- Write queue ---------------------------------------------------- */

/* The C lowering of DEV9's SimpleQueue<T>: one producer, one consumer,
 * a sentinel node always at head. The producer swaps a fresh sentinel
 * into head and fills in the old one; the ready flag publishes the
 * fill to the consumer. Its nodes and its writes' buffers come back
 * through the return lists (ATA.h). */

static ata_write_buf_t* ata_write_buf_new(uint32_t cap)
{
	ata_write_buf_t* b = (ata_write_buf_t*)malloc(offsetof(ata_write_buf_t, bytes) + (cap ? cap : 1));
	if (b)
		b->cap = cap;
	return b;
}

bool ata_write_queue_init(ata_write_queue_t* q)
{
	unsigned i;
	ata_queue_node_t* node;
	ata_write_buf_t* buf;

	memset(q, 0, sizeof(*q));
	/* the write queue's sentinel and the two lists' */
	if (!(node = (ata_queue_node_t*)calloc(1, sizeof(*node))))
		return false;
	q->tail = node;
	retro_atomic_int_init(&node->ready, 0);
	retro_atomic_ptr_init(&q->head, node);
	retro_atomic_store_release_ptr(&q->head, node);
	if (!(node = (ata_queue_node_t*)calloc(1, sizeof(*node))))
		return false;
	ata_return_list_init(&q->free_nodes, &node->link);
	if (!(buf = ata_write_buf_new(ATA_WRITE_BUF_SECTORS * 512)))
		return false;
	ata_return_list_init(&q->free_bufs, &buf->link);
	/* (made on this thread, put as the IO thread would: it is not yet
	 * running) */
	for (i = 0; i < ATA_WRITE_NODES; i++)
	{
		if (!(node = (ata_queue_node_t*)calloc(1, sizeof(*node))))
			return false;
		ata_return_list_put(&q->free_nodes, &node->link);
	}
	for (i = 0; i < ATA_WRITE_BUFS; i++)
	{
		if (!(buf = ata_write_buf_new(ATA_WRITE_BUF_SECTORS * 512)))
			return false;
		ata_return_list_put(&q->free_bufs, &buf->link);
	}
	return true;
}

/* Every queued write holds a buffer, of which there are fewer (and the
 * one spare) than nodes. */
typedef char ata_nodes_outnumber_buffers[ATA_WRITE_NODES > ATA_WRITE_BUFS + 1 ? 1 : -1];

/* Used by single queue thread (i.e. EE) */
void ata_write_queue_enqueue(ata_write_queue_t* q, const ata_write_entry_t* entry)
{
	/* A node back from the IO thread: there is one, as each queued write
	 * holds one of fewer buffers; next entry, and assigned to head */
	ata_queue_node_t* newHead = (ata_queue_node_t*)ata_return_list_take(&q->free_nodes);
	ata_queue_node_t* newEntry;
	if (!newHead)
		abort();
	newHead->next = NULL;
	retro_atomic_int_init(&newHead->ready, 0);
	newEntry = (ata_queue_node_t*)retro_atomic_exchange_ptr(&q->head, newHead);

	/* Fill in */
	newEntry->value = *entry;
	newEntry->next = newHead;

	/* Set ready (can be dequeued) */
	retro_atomic_store_release_int(&newEntry->ready, 1);
}

/* Used by single worker thread (i.e. IO) */
bool ata_write_queue_dequeue(ata_write_queue_t* q, ata_write_entry_t* entry)
{
	ata_queue_node_t* retEntry;

	if (!retro_atomic_load_acquire_int(&q->tail->ready))
		return false;

	retEntry = q->tail;
	q->tail = retEntry->next;

	*entry = retEntry->value;
	ata_return_list_put(&q->free_nodes, &retEntry->link);
	return true;
}

uint8_t* ata_write_buf_take(ata_write_queue_t* q, uint32_t length)
{
	ata_write_buf_t* b = NULL;
	if (length <= ATA_WRITE_BUF_BYTES)
	{
		if ((b = q->spare))
			q->spare = NULL;
		else
			b = (ata_write_buf_t*)ata_return_list_take(&q->free_bufs);
	}
	return b ? b->bytes : NULL;
}

static ata_write_buf_t* ata_write_buf_of(uint8_t* data)
{
	return (ata_write_buf_t*)(void*)(data - offsetof(ata_write_buf_t, bytes));
}

void ata_write_buf_give(ata_write_queue_t* q, uint8_t* data)
{
	ata_write_buf_t* b;
	if (!data)
		return;
	b = ata_write_buf_of(data);
	if (b->cap == ATA_WRITE_BUF_SECTORS * 512)
		ata_return_list_put(&q->free_bufs, &b->link);
	else
		free(b);
}

void ata_write_buf_drop(ata_write_queue_t* q, uint8_t* data)
{
	ata_write_buf_t* b;
	if (!data)
		return;
	b = ata_write_buf_of(data);
	if (b->cap == ATA_WRITE_BUF_SECTORS * 512 && !q->spare)
		q->spare = b;
	else
		free(b);
}

/* Note, next entry may not be ready to dequeue.
 * May return false negative when another thread is mid enqueue.
 * Intended to only be used from queue thread */
bool ata_write_queue_is_empty(ata_write_queue_t* q)
{
	return (ata_queue_node_t*)retro_atomic_load_acquire_ptr(&q->head) == q->tail;
}

void ata_write_queue_destroy(ata_write_queue_t* q)
{
	if (retro_atomic_load_acquire_ptr(&q->head))
	{
		if (!ata_write_queue_is_empty(q))
		{
			ata_write_entry_t entry;

			log_cb(RETRO_LOG_ERROR, "DEV9: Queue not empty\n");

			/* Empty queue. Unlike the templated original this knows
			 * what the payload is, so drained entries hand their data
			 * back instead of leaking it. */
			while (!ata_write_queue_is_empty(q))
			{
				if (ata_write_queue_dequeue(q, &entry))
					ata_write_buf_give(q, entry.data);
			}
		}

		/* One sentinel node always remains. */
		free(q->tail);
		retro_atomic_store_release_ptr(&q->head, NULL);
		q->tail = NULL;
	}
	if (q->free_nodes.tail)
		ata_return_list_free(&q->free_nodes);
	if (q->free_bufs.tail)
		ata_return_list_free(&q->free_bufs);
	free(q->spare);
	q->spare = NULL;
}

/* ---- IO thread ------------------------------------------------------ */

static void ata_io_read(ata_state_t* ata);
static bool ata_io_write(ata_state_t* ata, bool take_request);
static bool ata_io_sparse_cache_load(ata_state_t* ata);
static void ata_io_sparse_cache_update_location(ata_state_t* ata, uint64_t byteOffset);
static bool ata_io_sparse_zero(ata_state_t* ata, uint64_t byteOffset, uint64_t byteSize);
static bool ata_is_all_zero(const void* data, size_t len);

/* ioRead and ioWrite are requests: the EE sets one and announces it on
 * ioReadyEc, the IO thread clears it once served, and the EE looks for
 * that from ata_async() and the transfer rather than waiting for it. The
 * IO thread alone touches the image, so no read and write ever share its
 * file position. A read first writes what is queued, so it sees the
 * guest's writes the write cache has not flushed yet. */

static INLINE bool ata_io_pending(ata_state_t* ata)
{
	return (retro_atomic_load_acquire_int(&ata->ioRead)
		| retro_atomic_load_acquire_int(&ata->ioWrite)) != 0;
}

void ata_io_request(ata_state_t* ata, retro_atomic_int_t* request)
{
	retro_atomic_store_release_int(request, 1);
	retro_eventcount_notify(&ata->ioReadyEc);
}

void ata_io_thread_entry(void* userdata)
{
	ata_state_t* ata = (ata_state_t*)userdata;

	for (;;)
	{
		while (!ata_io_pending(ata))
		{
			int key = retro_eventcount_prepare_wait(&ata->ioReadyEc);
			if (ata_io_pending(ata))
			{
				retro_eventcount_cancel_wait(&ata->ioReadyEc);
				break;
			}
			retro_eventcount_commit_wait(&ata->ioReadyEc, key);
		}

		/* Read or Write */
		if (retro_atomic_load_acquire_int(&ata->ioRead))
			ata_io_read(ata);
		else if (retro_atomic_load_acquire_int(&ata->ioWrite))
		{
			if (!ata_io_write(ata, true) && retro_atomic_load_acquire_int(&ata->ioClose))
			{
				retro_atomic_store_release_int(&ata->ioClose, 0);
				return;
			}
		}
	}
}

/* A failed access to the image is logged once, until one succeeds. */
static void ata_io_result(ata_state_t* ata, bool ok, const char* what)
{
	if (ok)
		ata->ioErrorLogged = false;
	else if (!ata->ioErrorLogged)
	{
		ata->ioErrorLogged = true;
		log_cb(RETRO_LOG_ERROR, "DEV9: ATA: HDD image %s failed\n", what);
	}
}

/* The chunk asked for, into its slot. A read the host fails reads as
 * zeroes past what it did read, and says so (ioReqFailed). */
static void ata_io_read(ata_state_t* ata)
{
	const int64_t lba   = ata->ioReqLba;
	const int64_t bytes = (int64_t)ata->ioReqBytes;
	uint8_t* dst        = ata->readBuffer + (size_t)ata->ioReqSlot * ATA_READ_CHUNK_BYTES;
	int64_t got         = -1;

	while (ata_io_write(ata, false))
		;
	if (lba < 0)
		;
	else if (ata->hddImg)
		got = hdd_image_read(ata->hddImg, (uint64_t)lba * 512, dst, (uint32_t)bytes) ? bytes : -1;
	else if (filestream_seek(ata->hddImage, lba * 512, RETRO_VFS_SEEK_POSITION_START) >= 0)
		got = filestream_read(ata->hddImage, dst, bytes);
	ata->ioReqFailed = got != bytes;
	if (ata->ioReqFailed)
		memset(dst + (got > 0 ? got : 0), 0, (size_t)(bytes - (got > 0 ? got : 0)));
	ata_io_result(ata, !ata->ioReqFailed, "read");
	retro_atomic_store_release_int(&ata->ioRead, 0);
}

/* A write the host failed: the flush that follows reports it. */
static void ata_io_write_failed(ata_state_t* ata)
{
	retro_atomic_store_release_int(&ata->ioWriteFailed, 1);
	ata_io_result(ata, false, "write");
}

/* Writes the oldest queued write; false when there is none, and then,
 * with take_request, the write request is taken too. */
static bool ata_io_write(ata_state_t* ata, bool take_request)
{
	ata_write_entry_t entry;
	uint64_t imagePos;

	if (!ata_write_queue_dequeue(&ata->writeQueue, &entry))
	{
		/* A swap rather than a store: a request ata_close() set after
		 * the failed dequeue is read here, and with it the ioClose it
		 * published first. */
		if (take_request)
			retro_atomic_exchange_int(&ata->ioWrite, 0);
		return false;
	}

	imagePos = entry.sector * 512;
	if (ata->hddImg)
	{
		if (!hdd_image_write(ata->hddImg, imagePos, entry.data, entry.length) || !hdd_image_flush(ata->hddImg))
			ata_io_write_failed(ata);
		else
			ata_io_result(ata, true, "write");
		ata_write_buf_give(&ata->writeQueue, entry.data);
		return true;
	}
	if (filestream_seek(ata->hddImage, (int64_t)imagePos, RETRO_VFS_SEEK_POSITION_START) < 0)
	{
		ata_io_write_failed(ata);
		ata_write_buf_give(&ata->writeQueue, entry.data);
		return true;
	}
	if (ata->hddSparse)
	{
		uint32_t written = 0;
		while (written != entry.length)
		{
			uint32_t writeSize;
			bool sparseWrite;

			ata_io_sparse_cache_update_location(ata, imagePos + written);
			/* Align to sparse block size. */
			writeSize = (uint32_t)(ata->hddSparseBlockSize - ((imagePos + written) % ata->hddSparseBlockSize));
			/* Limit to size of write. */
			writeSize = MIN(writeSize, entry.length - written);

			sparseWrite = ata_is_all_zero(&entry.data[written], writeSize);

			if (sparseWrite)
			{
				if (!ata_io_sparse_zero(ata, imagePos + written, writeSize))
				{
					log_cb(RETRO_LOG_ERROR, "DEV9: ATA: File sparse write error\n");

					ata->hddSparse = false;
					free(ata->hddSparseBlock);
					ata->hddSparseBlock = NULL;
					ata->hddSparseBlockValid = false;

					/* Fallthough into other if statment. */
					sparseWrite = false;
				}
			}

			/* Also handles sparse write failures. */
			if (!sparseWrite)
			{
				/* Update cache. */
				if (ata->hddSparseBlockValid)
					memcpy(&ata->hddSparseBlock[(imagePos + written) - ata->HddSparseStart], &entry.data[written], writeSize);

				if (filestream_write(ata->hddImage, &entry.data[written], (int64_t)writeSize) != (int64_t)writeSize ||
					filestream_flush(ata->hddImage) != 0)
				{
					ata_io_write_failed(ata);
					break;
				}
			}
			written += writeSize;
		}
	}
	else
	{
		if (filestream_write(ata->hddImage, entry.data, (int64_t)entry.length) != (int64_t)entry.length ||
			filestream_flush(ata->hddImage) != 0)
			ata_io_write_failed(ata);
		else
			ata_io_result(ata, true, "write");
	}
	ata_write_buf_give(&ata->writeQueue, entry.data);
	return true;
}

/* False when the block cannot be read; the cache is then not valid. */
static bool ata_io_sparse_cache_load(ata_state_t* ata)
{
	/* Reads are bounds checked, but for the sectors read only.
	 * Need to bounds check for sparse block, to handle an edge case
	 * of a user providing a file with a size that dosn't align with
	 * the sparse block size. Normally that won't happen as we
	 * generate files of exact Gib size. */
	uint64_t readSize = ata->hddSparseBlockSize;
	const uint64_t posEnd = ata->HddSparseStart + ata->hddSparseBlockSize;
	int64_t orgPos;

	if (posEnd > ata->hddImageSize)
	{
		readSize = ata->hddSparseBlockSize - (posEnd - ata->hddImageSize);
		/* Zero cache for data beyond end of file. */
		memset(&ata->hddSparseBlock[readSize], 0, ata->hddSparseBlockSize - readSize);
	}

	/* Store file pointer. */
	orgPos = filestream_tell(ata->hddImage);

	/* The native-handle code asked the OS whether this block was still
	 * a hole (FSCTL_QUERY_ALLOCATED_RANGES, SEEK_HOLE) so it could skip
	 * the read. The VFS has no such query, so the block is always read;
	 * a hole reads back as zeroes straight out of the page cache, so
	 * this costs a copy rather than I/O and the cache contents come out
	 * identical. The flush keeps the read coherent with our own
	 * buffered writes on whatever backend the VFS resolved to. */
	filestream_flush(ata->hddImage);

	/* Load into cache. */
	if (orgPos < 0 ||
		filestream_seek(ata->hddImage, (int64_t)ata->HddSparseStart, RETRO_VFS_SEEK_POSITION_START) < 0 ||
		filestream_read(ata->hddImage, ata->hddSparseBlock, (int64_t)readSize) != (int64_t)readSize ||
		filestream_seek(ata->hddImage, orgPos, RETRO_VFS_SEEK_POSITION_START) < 0) /* Restore file pointer. */
		return false;

	ata->hddSparseBlockValid = true;
	return true;
}

static void ata_io_sparse_cache_update_location(ata_state_t* ata, uint64_t byteOffset)
{
	const uint64_t currentBlockStart = (byteOffset / ata->hddSparseBlockSize) * ata->hddSparseBlockSize;
	if (currentBlockStart != ata->HddSparseStart)
	{
		ata->HddSparseStart = currentBlockStart;
		ata->hddSparseBlockValid = false;
		/* Only update cache when we perform a sparse write. */
	}
}

/* Also sets hddImage write ptr. */
static bool ata_io_sparse_zero(ata_state_t* ata, uint64_t byteOffset, uint64_t byteSize)
{
	/* An unreadable block falls back to plain writes. */
	if (!ata->hddSparseBlockValid && !ata_io_sparse_cache_load(ata))
		return false;

	/* Write to cache */
	memset(&ata->hddSparseBlock[byteOffset - ata->HddSparseStart], 0, byteSize);

	/* Is block non-zero? */
	if (!ata_is_all_zero(ata->hddSparseBlock, ata->hddSparseBlockSize))
	{
		/* No, do normal write */
		if (filestream_write(ata->hddImage, &ata->hddSparseBlock[byteOffset - ata->HddSparseStart], (int64_t)byteSize) != (int64_t)byteSize ||
			filestream_flush(ata->hddImage) != 0)
			ata_io_write_failed(ata);
		return true;
	}

	/* Yes, try sparse write. filestream_punch_hole carries the whole
	 * platform matrix the native-handle code open-coded here --
	 * FSCTL_SET_ZERO_DATA (arming FSCTL_SET_SPARSE itself first),
	 * fallocate(FALLOC_FL_PUNCH_HOLE), fcntl(F_PUNCHHOLE) -- and
	 * returns -1 where the backend or filesystem cannot punch at all,
	 * upon which the caller falls back to plain writes for good. */
	if (filestream_punch_hole(ata->hddImage, (int64_t)ata->HddSparseStart, (int64_t)ata->hddSparseBlockSize) != 0)
		return false;

	if (filestream_seek(ata->hddImage, (int64_t)(byteOffset + byteSize), RETRO_VFS_SEEK_POSITION_START) < 0)
		ata_io_write_failed(ata);
	return true;
}

static bool ata_is_all_zero(const void* data, size_t len)
{
	/* Check with the biggest int available most of the array, but
	 * without aligning it, then check the end of the non aligned
	 * array bytewise. */
	const int64_t* pbi = (const int64_t*)data;
	const int64_t* pbiUpper = ((const int64_t*)(((const char*)data) + len)) - 1;
	const char* p;

	for (; pbi <= pbiUpper; pbi++)
		if (*pbi)
			return false;
	for (p = (const char*)pbi; p < ((const char*)data) + len; p++)
		if (*p)
			return false;
	return true;
}

/* ---- Read entry points (device thread) ------------------------------ */

uint8_t* ata_read_at(ata_state_t* ata, int offset)
{
	return ata->readBuffer + (size_t)((offset / ATA_READ_CHUNK_BYTES) & 1) * ATA_READ_CHUNK_BYTES
		+ (size_t)(offset % ATA_READ_CHUNK_BYTES);
}

int ata_read_ready(ata_state_t* ata)
{
	const int done = ata->rdChunksDone * ATA_READ_CHUNK_BYTES;
	return done < ata->rdBytes ? done : ata->rdBytes;
}

void ata_read_pump(ata_state_t* ata)
{
	int next;

	if (ata->rdChunkInFlight >= 0)
	{
		if (retro_atomic_load_acquire_int(&ata->ioRead))
			return;
		if (ata->ioReqGen == ata->rdGen)
		{
			if (!ata->ioReqFailed)
				ata->rdChunksDone = ata->rdChunkInFlight + 1;
			else if (ata->rdChunkInFlight == 0)
				ata->ioReadFailed = true;
			else
			{
				/* Mid-transfer: its zeroes go to the guest, and the
				 * command ends in the error. */
				ata->rdChunksDone = ata->rdChunkInFlight + 1;
				ata->regStatus   |= (uint8_t)ATA_STAT_ERR;
				ata->regError    |= (uint8_t)ATA_ERR_ECC;
			}
		}
		ata->rdChunkInFlight = -1;
	}

	/* Chunk n takes the slot of n - 2, once the transfer is past it. */
	next = ata->rdChunksDone;
	if (ata->ioReadFailed || next >= ata->rdChunks
		|| (next >= 2 && ata->rdTransferred < (next - 1) * ATA_READ_CHUNK_BYTES))
		return;
	{
		const int off  = next * ATA_READ_CHUNK_BYTES;
		const int left = ata->rdBytes - off;
		ata->ioReqLba   = ata->rdLba < 0 ? -1 : ata->rdLba + off / 512;
		ata->ioReqBytes = (uint32_t)(left < ATA_READ_CHUNK_BYTES ? left : ATA_READ_CHUNK_BYTES);
		ata->ioReqSlot  = (uint32_t)(next & 1);
		ata->ioReqGen   = ata->rdGen;
		ata->rdChunkInFlight = next;
		ata_io_request(ata, &ata->ioRead);
	}
}

void ata_hdd_read(ata_state_t* ata, ata_cmd_fn drqCMD)
{
	ata->nsectorLeft = 0;

	if (!ata_hdd_can_assess_or_set_error(ata))
		return;

	ata->nsectorLeft   = ata->nsector;
	ata->rdTransferred = 0;
	ata->ioReadFailed  = false;
	ata->rdGen++;
	ata->rdLba         = ata_hdd_get_lba(ata);
	ata->rdBytes       = ata->nsector * 512;
	ata->rdChunks      = (ata->rdBytes + ATA_READ_CHUNK_BYTES - 1) / ATA_READ_CHUNK_BYTES;
	ata->rdChunksDone  = 0;
	ata->rdNeed        = ata->rdBytes < ATA_READ_CHUNK_BYTES ? ata->rdBytes : ATA_READ_CHUNK_BYTES;
	ata->waitingCmd    = drqCMD;
	/* (a chunk an older command still has in flight is dropped first) */
	ata_read_pump(ata);
}

void ata_hdd_read_failed(ata_state_t* ata)
{
	ata->ioReadFailed = false;
	ata->nsectorLeft  = 0;
	ata->regStatus   |= (uint8_t)ATA_STAT_ERR;
	ata->regError    |= (uint8_t)ATA_ERR_ECC; /* uncorrectable data */
	ata_post_cmd_no_data(ata);
}

bool ata_hdd_can_assess_or_set_error(ata_state_t* ata)
{
	if (!ata_hdd_can_access(ata, &ata->nsector))
	{
		/* Read what we can */
		ata->regStatus |= (uint8_t)ATA_STAT_ERR;
		ata->regError |= (uint8_t)ATA_ERR_ID;
		if (ata->nsector == -1)
		{
			ata_post_cmd_no_data(ata);
			return false;
		}
	}
	return true;
}

void ata_hdd_set_error_at_transfer_end(ata_state_t* ata)
{
	uint64_t currSect = (uint64_t)ata_hdd_get_lba(ata);
	currSect += (uint64_t)ata->nsector;
	if ((ata->regStatus & ATA_STAT_ERR) != 0)
	{
		/* Error condition
		 * Write errored sector to LBA */
		currSect++;
		ata_hdd_set_lba(ata, currSect);
	}
}
