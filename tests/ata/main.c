/* The DEV9 HDD's IO thread handshake, on the real ATA code.
 *
 * The EE side queues sector writes and has the IO thread flush them,
 * starts asynchronous reads and collects them from ata_async(), and
 * reads synchronously, which withdraws any pending write and waits for
 * the IO thread to be idle before it seeks the image itself. Both
 * threads seek the one RFILE, so a write the IO thread starts during a
 * synchronous read moves the read's file position under it.
 *
 * The image has two halves. The first takes only writes, the second is
 * a fixed pattern that only reads touch, so any read that comes back
 * different saw the IO thread's seek or write mid-read. After each
 * round the device is closed with writes still queued, which the IO
 * thread must flush before it exits, and the first half is checked
 * against the last write queued for every sector.
 *
 * A last round counts what the device allocates while the guest reads
 * and writes (ATA_COUNT_ALLOCS, where build.sh wraps malloc): nothing,
 * a dynamic VHD's new blocks included. An LBA48 read of many chunks then
 * goes out by DMA as the disk reads it, across the two read slots, and
 * sees a write still queued in its range; it allocates nothing either.
 * So does an LBA48 write of many buffers' worth, sent by DMA no faster
 * than the SPEED FIFO lets it while every buffer is queued. Its writes are each written
 * before the next is queued, so the buffers queued stay within the
 * pool (a guest that queues more is given buffers of its own).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <libretro.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "DEV9/ATA/ATA.h"
#include "../hddimage/images.h"

#define REGION_SECTORS 256
#define IMAGE_SECTORS  (REGION_SECTORS * 2)
#define MAX_RUN        8
#define ROUNDS         6
#define OPS_PER_ROUND  3000

#ifdef ATA_COUNT_ALLOCS
/* The allocator, wrapped (ld --wrap): what any thread allocates while
 * s_counting is set is counted. */
void* __real_malloc(size_t n);
void* __real_calloc(size_t n, size_t size);
void* __real_realloc(void* p, size_t n);
void* __wrap_malloc(size_t n);
void* __wrap_calloc(size_t n, size_t size);
void* __wrap_realloc(void* p, size_t n);
static retro_atomic_int_t s_counting;
static retro_atomic_int_t s_allocs;
static void count_alloc(void)
{
	if (retro_atomic_load_acquire_int(&s_counting))
		retro_atomic_inc_int(&s_allocs);
}
void* __wrap_malloc(size_t n) { count_alloc(); return __real_malloc(n); }
void* __wrap_calloc(size_t n, size_t size) { count_alloc(); return __real_calloc(n, size); }
void* __wrap_realloc(void* p, size_t n) { count_alloc(); return __real_realloc(p, n); }
#endif

/* Each write written before the next is queued (the counted round). */
static int s_drain;

static void harness_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN)
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

retro_log_printf_t log_cb = harness_log;

void _DEV9irq(int cause, int cycles) { (void)cause; (void)cycles; }
void dev9_irq_cause_clear(int bits) { (void)bits; }
static int s_dma_enabled;
int dev9_ata_dma_enabled(void) { return s_dma_enabled; }

static unsigned rng_state = 12345u;

static unsigned rng(void)
{
	rng_state = rng_state * 1103515245u + 12345u;
	return (rng_state >> 8) & 0xffffffu;
}

static uint8_t fixed_byte(unsigned sector, unsigned i)
{
	return (uint8_t)(((sector * 131u) + (i * 7u)) ^ 0x5au);
}

static uint8_t written_byte(unsigned stamp, unsigned i)
{
	/* stamp 0 is the image's initial contents, an all-zero sector. A
	 * zero sector also exercises the sparse path where the file
	 * system can punch holes. */
	if (stamp == 0 || (stamp % 5u) == 0)
		return 0;
	return (uint8_t)((stamp * 29u) + i);
}

/* Last stamp queued for each sector of the write half. */
static unsigned model[REGION_SECTORS];
static unsigned stamp_next = 1;

static unsigned failures;
static unsigned reads_checked;
static int      pending_lba;
static int      pending_count;
static int      async_done;

static void fail(const char* what, int lba, int i)
{
	if (failures++ < 8)
		fprintf(stderr, "  FAIL: %s at sector %d byte %d\n", what, lba, i);
}

static void check_fixed(ata_state_t* ata, int lba, int count)
{
	int s, i;
	for (s = 0; s < count; s++)
	{
		const uint8_t* p = ata_read_at(ata, s * 512);
		for (i = 0; i < 512; i++)
		{
			if (p[i] != fixed_byte((unsigned)(lba + s), (unsigned)i))
			{
				fail("read of the fixed half came back changed", lba + s, i);
				return;
			}
		}
	}
	reads_checked++;
}

static void on_async_read(ata_state_t* ata)
{
	check_fixed(ata, pending_lba, pending_count);
	async_done = 1;
}

static void set_read(ata_state_t* ata)
{
	pending_count = 1 + (int)(rng() % MAX_RUN);
	pending_lba   = REGION_SECTORS + (int)(rng() % (REGION_SECTORS - MAX_RUN));
	ata->regSelect = 0x40;
	ata->lba48     = false;
	ata_hdd_set_lba(ata, pending_lba);
	ata->nsector   = pending_count;
}

static void tick(ata_state_t* ata)
{
	ata->regStatus = ATA_STAT_READY;
	ata_async(ata, 0);
}

static void queue_write(ata_state_t* ata)
{
	ata_write_entry_t entry;
	int count = 1 + (int)(rng() % MAX_RUN);
	int lba   = (int)(rng() % (REGION_SECTORS - MAX_RUN));
	int s, i;

	/* With every buffer queued the guest waits for the IO thread. */
	while (!(entry.data = ata_write_buf_take(&ata->writeQueue, (uint32_t)count * 512)))
	{
		tick(ata);
		sthread_yield();
	}
	entry.sector = (uint64_t)lba;
	entry.length = (uint32_t)count * 512;
	for (s = 0; s < count; s++)
	{
		unsigned stamp = stamp_next++;
		for (i = 0; i < 512; i++)
			entry.data[s * 512 + i] = written_byte(stamp, (unsigned)i);
		model[lba + s] = stamp;
	}
	ata_write_queue_enqueue(&ata->writeQueue, &entry);
}

static void op(ata_state_t* ata)
{
	switch (rng() % 4)
	{
		case 0:
		case 1:
			queue_write(ata);
			tick(ata);
			while (s_drain && (!ata_write_queue_is_empty(&ata->writeQueue)
				|| retro_atomic_load_acquire_int(&ata->ioWrite)))
			{
				tick(ata);
				sthread_yield();
			}
			break;
		default:
			set_read(ata);
			async_done = 0;
			ata_hdd_read(ata, on_async_read);
			while (!async_done)
			{
				tick(ata);
				sthread_yield();
			}
			break;
	}
}

/* The kind the suite runs on: a raw file, or through HddImage.c a
 * dynamic VHD (blocks made as the writes come) or a CHD (the fixed half
 * in the CHD, the writes in its overlay). */
static int s_kind = HDD_IMAGE_RAW;

static int make_image(const char* path)
{
	static uint8_t disk[IMAGE_SECTORS * 512];
	char ovl[1024];
	unsigned s, i;
	FILE* f;

	memset(disk, 0, sizeof(disk));
	for (s = REGION_SECTORS; s < IMAGE_SECTORS; s++)
		for (i = 0; i < 512; i++)
			disk[s * 512 + i] = fixed_byte(s, i);
	if (s_kind == HDD_IMAGE_CHD)
	{
		sprintf(ovl, "%s" HDD_IMAGE_OVERLAY_SUFFIX, path);
		remove(ovl);
		return img_write_chd(path, disk, sizeof(disk), 4096, 1);
	}
	if (s_kind == HDD_IMAGE_VHD)
	{
		hdd_image_t* img;
		int ok;
		/* 16 KiB blocks, so the run allocates them as it goes. */
		if (!img_write_dynamic_vhd(path, sizeof(disk), 16384) || !(img = hdd_image_open(path)))
			return 0;
		ok = hdd_image_write(img, REGION_SECTORS * 512, disk + REGION_SECTORS * 512,
			(IMAGE_SECTORS - REGION_SECTORS) * 512);
		hdd_image_close(img);
		return ok;
	}
	if (!(f = fopen(path, "wb")))
		return 0;
	fwrite(disk, 1, sizeof(disk), f);
	fclose(f);
	return 1;
}

static void check_image(const char* path, int round)
{
	uint8_t sector[512];
	unsigned s, i;
	FILE* f = NULL;
	hdd_image_t* img = NULL;
	if (s_kind == HDD_IMAGE_RAW ? !(f = fopen(path, "rb")) : !(img = hdd_image_open(path)))
	{
		fail("image could not be reopened", -1, -1);
		return;
	}
	for (s = 0; s < IMAGE_SECTORS; s++)
	{
		if (f ? fread(sector, 1, sizeof(sector), f) != sizeof(sector)
		      : !hdd_image_read(img, (uint64_t)s * 512, sector, sizeof(sector)))
		{
			fail("image came back short", (int)s, -1);
			break;
		}
		for (i = 0; i < 512; i++)
		{
			uint8_t want = s < REGION_SECTORS ? written_byte(model[s], i) : fixed_byte(s, i);
			if (sector[i] != want)
			{
				fprintf(stderr, "  round %d:", round);
				fail(s < REGION_SECTORS ? "queued write did not land" : "fixed half was overwritten",
					(int)s, (int)i);
				s = IMAGE_SECTORS;
				break;
			}
		}
	}
	if (f)
		fclose(f);
	hdd_image_close(img);
}

static void on_dma_ready(ata_state_t* ata)
{
	(void)ata;
	async_done = 1;
}

/* An LBA48 read of BIG_READ sectors, five chunks: given out by DMA in
 * uneven pieces no larger than what the disk has read, while the IO
 * thread reads the chunk after into the slot the guest has finished
 * with. A write queued and not yet flushed inside its range is what the
 * read returns there. Nothing is allocated from the command to its end. */
#define BIG_SECTORS 1400
#define BIG_LBA     60
#define BIG_READ    1300
#define BIG_WRITTEN 700
static void check_big_read(void)
{
	static const char* path = "ata_big.img";
	static uint8_t iop[48 * 1024];
	ata_write_entry_t entry;
	ata_state_t* ata;
	unsigned s, i;
	int at = 0, stalls = 0, bad = 0;
	FILE* f;

	if (!(f = fopen(path, "wb")))
	{
		fail("big read: image", 0, 0);
		return;
	}
	for (s = 0; s < BIG_SECTORS; s++)
		for (i = 0; i < 512; i++)
			fputc(fixed_byte(s, i), f);
	fclose(f);
	ata = ata_new();
	if (!ata || ata_open(ata, path, BIG_SECTORS) != 0)
	{
		fail("big read: ata_open", 0, 0);
		return;
	}
	s_dma_enabled  = 1;
	ata->udmaMode  = 5;
	ata->regSelect = 0x40;
	ata->lba48     = true;

	entry.data   = ata_write_buf_take(&ata->writeQueue, 512);
	entry.sector = BIG_WRITTEN;
	entry.length = 512;
	if (!entry.data)
		abort();
	memset(entry.data, 0xc3, 512);
	ata_write_queue_enqueue(&ata->writeQueue, &entry);

#ifdef ATA_COUNT_ALLOCS
	retro_atomic_store_release_int(&s_allocs, 0);
	retro_atomic_store_release_int(&s_counting, 1);
#endif
	ata_hdd_set_lba(ata, BIG_LBA);
	ata->nsector = BIG_READ;
	async_done   = 0;
	ata_hdd_read(ata, on_dma_ready);
	while (!async_done)
	{
		ata_async(ata, 0);
		sthread_yield();
	}
	while (at < BIG_READ * 512 && !bad)
	{
		int ready = ata_read_ready(ata) - at;
		int n     = (int)(512 * (1 + rng() % (sizeof(iop) / 512)));
		if (ready <= 0)
		{
			stalls++;
			ata_async(ata, 0);
			sthread_yield();
			continue;
		}
		if (n > ready)
			n = ready;
		ata_read_dma8_mem(ata, iop, n);
		for (i = 0; i < (unsigned)n; i++)
		{
			const unsigned sector = BIG_LBA + (unsigned)(at + (int)i) / 512;
			const uint8_t want = sector == BIG_WRITTEN ? 0xc3 : fixed_byte(sector, (unsigned)(at + (int)i) % 512);
			if (iop[i] != want)
			{
				fail(sector == BIG_WRITTEN ? "big read: the queued write was not what the read saw"
				                           : "big read: a chunk came back wrong", (int)sector, (int)((at + (int)i) % 512));
				bad = 1;
				break;
			}
		}
		at += n;
	}
#ifdef ATA_COUNT_ALLOCS
	retro_atomic_store_release_int(&s_counting, 0);
	if ((s = (unsigned)retro_atomic_load_acquire_int(&s_allocs)) != 0)
		fail("big read: allocated during the command", (int)s, -1);
#endif
	if (!bad && (ata->nsector != 0 || ata->dmaReady))
		fail("big read: the command did not complete", -1, -1);
	if (!bad && (ata->regStatus & ATA_STAT_ERR))
		fail("big read: ended in an error", -1, -1);

	/* A reset while a read is in flight: the read is gone, and the next
	 * one gets its own sectors, not the abandoned one's. */
	ata_hdd_set_lba(ata, BIG_LBA);
	ata->nsector = BIG_READ;
	async_done   = 0;
	ata_hdd_read(ata, on_dma_ready);
	ata_hard_reset(ata);
	for (i = 0; i < 2000; i++)
	{
		ata_async(ata, 0);
		sthread_yield();
	}
	if (async_done)
		fail("big read: a read abandoned by a reset still went on", -1, -1);
	ata->udmaMode  = 5;
	ata->regSelect = 0x40;
	ata->lba48     = true;
	ata_hdd_set_lba(ata, 3);
	ata->nsector = 1;
	async_done   = 0;
	ata_hdd_read(ata, on_dma_ready);
	while (!async_done)
	{
		ata_async(ata, 0);
		sthread_yield();
	}
	ata_read_dma8_mem(ata, iop, 512);
	for (i = 0; i < 512; i++)
		if (iop[i] != fixed_byte(3, i))
		{
			fail("big read: the read after a reset got another's sectors", 3, (int)i);
			break;
		}
	s_dma_enabled = 0;
	ata_free(ata);
	remove(path);
	(void)stalls;
}

/* An LBA48 write of BIG_WRITE sectors, five buffers' worth, sent by DMA
 * in uneven pieces with no more past what the drive has taken than the
 * SPEED FIFO holds, while every pooled buffer starts out queued behind
 * writes the IO thread has not been asked to make: the write waits in
 * the FIFO's room until buffers come back, and lands whole. */
#define BIG_WRITE     1200
#define BIG_WRITE_LBA 100
static uint8_t big_written(unsigned sector, unsigned i)
{
	return (uint8_t)(sector * 7u + i * 13u + 1u);
}
static void check_big_write(void)
{
	static const char* path = "ata_bigw.img";
	static uint8_t iop[24 * 1024];
	uint8_t* held[ATA_WRITE_BUFS + 1];
	ata_state_t* ata;
	unsigned s, i, nheld = 0;
	int at = 0, staged = 0;
	FILE* f;

	if (!(f = fopen(path, "wb")))
	{
		fail("big write: image", 0, 0);
		return;
	}
	for (s = 0; s < BIG_SECTORS; s++)
		for (i = 0; i < 512; i++)
			fputc(fixed_byte(s, i), f);
	fclose(f);
	ata = ata_new();
	if (!ata || ata_open(ata, path, BIG_SECTORS) != 0)
	{
		fail("big write: ata_open", 0, 0);
		return;
	}
	s_dma_enabled  = 1;
	ata->udmaMode  = 5;
	ata->regSelect = 0x40;
	ata->lba48     = true;

	/* every buffer taken: the write starts with none */
	while (nheld < ATA_WRITE_BUFS + 1 && (held[nheld] = ata_write_buf_take(&ata->writeQueue, 512)))
		nheld++;

#ifdef ATA_COUNT_ALLOCS
	retro_atomic_store_release_int(&s_allocs, 0);
	retro_atomic_store_release_int(&s_counting, 1);
#endif
	ata_hdd_set_lba(ata, BIG_WRITE_LBA);
	ata->nsector             = BIG_WRITE;
	ata->nsectorLeft         = BIG_WRITE;
	ata->wrTransferred       = 0;
	ata->wrBase              = 0;
	ata->wrLanded            = 0;
	ata->wrStaged            = 0;
	ata->wrFinishing         = false;
	ata->currentWrite        = NULL;
	ata->currentWriteSectors = BIG_WRITE_LBA;
	ata->dmaReady            = true;
	while (at < BIG_WRITE * 512)
	{
		int room = ata_write_landed(ata) + ATA_WRITE_STAGE_BYTES - at;
		int n    = (int)(512 * (1 + rng() % (sizeof(iop) / 512)));
		if (room <= 0)
		{
			/* the FIFO is full: hand the buffers back as written */
			staged = 1;
			if (nheld)
			{
				ata_write_entry_t entry;
				entry.data   = held[--nheld];
				entry.sector = BIG_SECTORS - 1;
				entry.length = 512;
				for (i = 0; i < 512; i++)
					entry.data[i] = fixed_byte(BIG_SECTORS - 1, i);
				ata_write_queue_enqueue(&ata->writeQueue, &entry);
				ata_io_request(ata, &ata->ioWrite);
			}
			ata_write_pump(ata);
			sthread_yield();
			continue;
		}
		if (n > room)
			n = room;
		if (n > BIG_WRITE * 512 - at)
			n = BIG_WRITE * 512 - at;
		for (i = 0; i < (unsigned)n; i++)
			iop[i] = big_written(BIG_WRITE_LBA + (unsigned)(at + (int)i) / 512, (unsigned)(at + (int)i) % 512);
		ata_write_dma8_mem(ata, iop, n);
		at += n;
	}
	while (ata->dmaReady)
	{
		ata_write_pump(ata);
		sthread_yield();
	}
#ifdef ATA_COUNT_ALLOCS
	retro_atomic_store_release_int(&s_counting, 0);
	if ((s = (unsigned)retro_atomic_load_acquire_int(&s_allocs)) != 0)
		fail("big write: allocated during the command", (int)s, -1);
#endif
	if (!staged)
		fail("big write: never waited for a buffer", -1, -1);
	if (ata->regStatus & ATA_STAT_ERR)
		fail("big write: ended in an error", -1, -1);
	s_dma_enabled = 0;
	ata_free(ata);

	if (!(f = fopen(path, "rb")))
	{
		fail("big write: reopen", 0, 0);
		return;
	}
	for (s = 0; s < BIG_SECTORS; s++)
		for (i = 0; i < 512; i++)
		{
			const int c = fgetc(f);
			const int want = s >= BIG_WRITE_LBA && s < BIG_WRITE_LBA + BIG_WRITE
				? big_written(s, i) : fixed_byte(s, i);
			if (c != want)
			{
				fail("big write: the image does not hold what was sent", (int)s, (int)i);
				s = BIG_SECTORS;
				break;
			}
		}
	fclose(f);
	remove(path);
}

/* A guest DMA longer than the command's sectors: a write keeps only what
 * the sectors hold, a read gives the sectors and then zeroes. */
static void check_dma_bounds(const char* path)
{
	static uint8_t iop[256 * 1024];
	ata_state_t* ata = ata_new();
	size_t i;
	int bad = 0;

	if (!ata || ata_open(ata, path, IMAGE_SECTORS) != 0)
	{
		fail("dma: ata_open", 0, 0);
		return;
	}
	s_dma_enabled = 1;
	ata->udmaMode  = 5;
	ata->regSelect = 0x40;
	ata->lba48     = false;
	ata_hdd_set_lba(ata, 0);

	ata->nsector             = 1;
	/* as ata_hdd_write_dma leaves it for the DMA */
	ata->wrTransferred       = 0;
	ata->wrBase              = 0;
	ata->wrLanded            = 0;
	ata->wrStaged            = 0;
	ata->currentWrite        = NULL;
	ata->currentWriteSectors = 0;
	ata->dmaReady            = true;
	memset(iop, 0x5a, 4096);
	ata_write_dma8_mem(ata, iop, 4096);
	if (ata->currentWrite != NULL || ata->wrTransferred != 0)
		fail("dma: a write longer than its sector completes the command", 0, 0);

	/* Sector 0 now holds the write: drained ahead of the read. */
	ata_hdd_set_lba(ata, 0);
	ata->nsector = 1;
	async_done   = 0;
	ata_hdd_read(ata, on_dma_ready);
	while (!async_done)
	{
		ata_async(ata, 0);
		sthread_yield();
	}
	memset(iop, 0xee, sizeof(iop));
	ata_read_dma8_mem(ata, iop, (int)sizeof(iop));
	for (i = 0; i < sizeof(iop); i++)
		if (iop[i] != (i < 512 ? 0x5a : 0x00))
			bad = 1;
	if (bad)
		fail("dma: a read longer than its sector gives the sector, then zeroes", 0, 0);

	s_dma_enabled = 0;
	ata_free(ata);
}

/* The drive's SCE security block, as SCE_IDENTIFY_DRIVE answers it: a
 * Python 2 game's HDD comes with the one it was paired to. */
static void check_hdd_id(const char* path)
{
	static const char* id = "ata_test.hddid";
	uint8_t data[600];
	ata_state_t* ata = ata_new();
	size_t i;
	FILE* f;
	int bad = 0;

	if (!ata || ata_open(ata, path, IMAGE_SECTORS) != 0)
	{
		fail("hdd id: ata_open", 0, 0);
		return;
	}
	for (i = 0; i < sizeof(data); i++)
		data[i] = (uint8_t)(i * 3 + 1);

	f = fopen(id, "wb");
	fwrite(data, 1, 100, f);
	fclose(f);
	if (!ata_load_hdd_id(ata, id) || memcmp(ata->sceSec, data, 100))
		bad = 1;
	for (i = 100; i < sizeof(ata->sceSec); i++)
		if (ata->sceSec[i])
			bad = 1;
	if (bad)
		fail("hdd id: a short file is the block's start, zeroes after it", 0, 0);

	f = fopen(id, "wb");
	fwrite(data, 1, sizeof(data), f);
	fclose(f);
	if (!ata_load_hdd_id(ata, id) || memcmp(ata->sceSec, data, sizeof(ata->sceSec)))
		fail("hdd id: a long file gives its first 512 bytes", 0, 0);

	remove(id);
	if (ata_load_hdd_id(ata, id) || ata_load_hdd_id(ata, NULL))
		fail("hdd id: no file reports so", 0, 0);
	for (i = 0; i < sizeof(ata->sceSec); i++)
		if (ata->sceSec[i])
			fail("hdd id: no file leaves no old identity behind", 0, 0);
	ata_free(ata);
}

int main(int argc, char** argv)
{
	const char* path = "ata_test.img";
	int round, n;

	if (argc > 1 && !strcmp(argv[1], "vhd"))
	{
		s_kind = HDD_IMAGE_VHD;
		path = "ata_test.vhd";
	}
	else if (argc > 1 && !strcmp(argv[1], "chd"))
	{
		s_kind = HDD_IMAGE_CHD;
		path = "ata_test.chd";
	}

	if (!make_image(path))
	{
		fprintf(stderr, "  FAIL: could not create %s\n", path);
		return 1;
	}

	for (round = 0; round < ROUNDS; round++)
	{
		ata_state_t* ata = ata_new();
		if (!ata || ata_open(ata, path, IMAGE_SECTORS) != 0)
		{
			fprintf(stderr, "  FAIL: ata_open\n");
			return 1;
		}

		for (n = 0; n < OPS_PER_ROUND; n++)
			op(ata);

		/* Close with writes still queued: the IO thread flushes them
		 * on its way out. */
		for (n = 0; n < 16; n++)
			queue_write(ata);
		ata_free(ata);

		check_image(path, round);
	}

#ifdef ATA_COUNT_ALLOCS
	{
		ata_state_t* ata;
		/* A fresh image: a dynamic VHD makes the write half's blocks as
		 * the round writes them. */
		memset(model, 0, sizeof(model));
		if (!make_image(path))
		{
			fprintf(stderr, "  FAIL: could not create %s\n", path);
			return 1;
		}
		ata = ata_new();
		if (!ata || ata_open(ata, path, IMAGE_SECTORS) != 0)
		{
			fprintf(stderr, "  FAIL: ata_open\n");
			return 1;
		}
		s_drain = 1;
		retro_atomic_store_release_int(&s_counting, 1);
		for (n = 0; n < OPS_PER_ROUND; n++)
			op(ata);
		retro_atomic_store_release_int(&s_counting, 0);
		s_drain = 0;
		ata_free(ata);
		check_image(path, ROUNDS);
		if ((n = retro_atomic_load_acquire_int(&s_allocs)) != 0)
		{
			fprintf(stderr, "  FAIL: %d allocations while the guest read and wrote\n", n);
			failures++;
		}
	}
#endif

	check_dma_bounds(path);
	check_hdd_id(path);
	if (s_kind == HDD_IMAGE_RAW)
	{
		check_big_read();
		check_big_write();
	}
	remove(path);

	if (failures)
	{
		fprintf(stderr, "  %u failures\n", failures);
		return 1;
	}
	if (s_kind == HDD_IMAGE_CHD)
	{
		char ovl[1024];
		sprintf(ovl, "%s" HDD_IMAGE_OVERLAY_SUFFIX, path);
		remove(ovl);
	}
#ifdef ATA_COUNT_ALLOCS
	printf("  ok (%s): nothing allocated while the guest read and wrote\n",
		s_kind == HDD_IMAGE_VHD ? "dynamic VHD" : s_kind == HDD_IMAGE_CHD ? "CHD and overlay" : "raw");
#endif
	printf("  ok (%s): %u reads unchanged across %d rounds, every queued write landed\n",
		s_kind == HDD_IMAGE_VHD ? "dynamic VHD" : s_kind == HDD_IMAGE_CHD ? "CHD and overlay" : "raw",
		reads_checked, ROUNDS);
	return 0;
}
