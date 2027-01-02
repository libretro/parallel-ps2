/* See state_ext.h. C89. */
#include <string.h>

#include "state_ext.h"
#include "../patch_manager/patch_manager.h"
#include "audio_queue.h"
#include "../pcsx2/MTGSOwner.h"
#include "../pcsx2/IopBios.h"
#include "../pcsx2/IPU/ipu_decode_state.h"
#include "../pcsx2/Mdec.h"
#include "../pcsx2/ps2/pgifio.h"

/* Room for the queued audio a state carries: the pending frame's, at
 * most 960 stereo samples, and what the EE mixed after its vsync before
 * the pause took. More than that is queued only while the frontend is
 * not taking audio, and then the oldest is kept. */
#define STATE_EXT_AUDIO   16384

#define STATE_EXT_VERSION 6
#define STATE_EXT_MAGIC   "LRPS2EXT"

/* Offsets into the block. Every value is a 32-bit word in the host's
 * order, as in the rest of the state. */
#define EXT_REGS          0
#define EXT_WORDS         (EXT_REGS + sizeof(mtgs_pending.regs))
#define EXT_W_PENDING     0
#define EXT_W_FIELD       1
#define EXT_W_REGS_WRITTEN 2
#define EXT_W_AUDIO_BYTES 3
#define EXT_W_AUDIO_MARK  4
#define EXT_W_IPU_MBA     5
#define EXT_W_IPU_IDEC    6
#define EXT_W_IPU_BDEC    7
#define EXT_NWORDS        8
#define EXT_AUDIO         (EXT_WORDS + EXT_NWORDS * 4)
/* Versions 2 and 3 append loader-attempt and Tekken display-mode words.
 * Version 4 appends the RR5 layout without moving shipped payload offsets. */
#define EXT_FAST_IO_STATE (EXT_AUDIO + STATE_EXT_AUDIO)
#define EXT_V1_SIZE       (EXT_FAST_IO_STATE + 16)
#define EXT_V2_SIZE       (EXT_FAST_IO_STATE + 4 + 16)
#define EXT_DISPLAY_MODE  (EXT_FAST_IO_STATE + 4)
#define EXT_DISPLAY       (EXT_DISPLAY_MODE + 4)
#define EXT_V3_SIZE       (EXT_DISPLAY_MODE + 4 + 16)
#define EXT_RR5_V3_SIZE   (EXT_FAST_IO_STATE + 4 + 12 + 16)
#define EXT_V4_SIZE       (EXT_DISPLAY + 12 + 16)
/* Version 5 appends the PS1 movie decoder (Mdec.h): its tables are loaded
 * once for a whole movie, so a state taken during one played on grey
 * without them. */
#define EXT_MDEC          (EXT_DISPLAY + 12)
#define EXT_V5_SIZE       (EXT_MDEC + MDEC_STATE_SIZE + 16)
/* Version 6 appends the bridge to the PS1 GPU (ps2/pgifio.h): the words a
 * PS1 game's GPU writes wait in, and the DMA in flight. */
#define EXT_PGIF          (EXT_MDEC + MDEC_STATE_SIZE)
#define EXT_FOOTER        (EXT_PGIF + PGIF_STATE_SIZE)
#define EXT_SIZE          (EXT_FOOTER + 16)

static uint32_t display_layout[3];

void state_ext_set_display_layout(uint32_t width, uint32_t mode, uint32_t crc)
{
	display_layout[0] = width;
	display_layout[1] = mode;
	display_layout[2] = crc;
}

static void put32(unsigned char *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }

size_t state_ext_size(void)
{
	return EXT_SIZE;
}

void state_ext_write(void *dst)
{
	unsigned char *p = (unsigned char*)dst;
	unsigned char *w = p + EXT_WORDS;
	uint32_t before_mark;
	size_t   audio;

	/* (the decoder and the PS1 GPU's bridge write every byte of their
	 * parts themselves) */
	memset(p, 0, EXT_MDEC);
	memset(p + EXT_FOOTER, 0, EXT_SIZE - EXT_FOOTER);
	mdecStateSave(p + EXT_MDEC);
	pgifStateSave(p + EXT_PGIF);
	memcpy(p + EXT_REGS, mtgs_pending.regs, sizeof(mtgs_pending.regs));
	audio = audio_queue_save(p + EXT_AUDIO, STATE_EXT_AUDIO,
			mtgs_pending.audio_mark, &before_mark);

	put32(w + 4 * EXT_W_PENDING,      mtgs_pending.pending);
	put32(w + 4 * EXT_W_FIELD,        mtgs_pending.field);
	put32(w + 4 * EXT_W_REGS_WRITTEN, mtgs_pending.registers_written);
	put32(w + 4 * EXT_W_AUDIO_BYTES,  (uint32_t)audio);
	put32(w + 4 * EXT_W_AUDIO_MARK,   before_mark);
	put32(w + 4 * EXT_W_IPU_MBA,      (uint32_t)ipu_decode.mba_count);
	put32(w + 4 * EXT_W_IPU_IDEC,     (uint32_t)ipu_decode.idec_ready);
	put32(w + 4 * EXT_W_IPU_BDEC,     (uint32_t)ipu_decode.bdec_ready);

	put32(p + EXT_FAST_IO_STATE, irxGetTTTFastIOState());
	put32(p + EXT_DISPLAY_MODE, (uint32_t)lrps2_patch_manager_display_state_mode());
	memcpy(p + EXT_DISPLAY, display_layout, sizeof(display_layout));
	put32(p + EXT_FOOTER,     (uint32_t)EXT_SIZE);
	put32(p + EXT_FOOTER + 4, STATE_EXT_VERSION);
	memcpy(p + EXT_FOOTER + 8, STATE_EXT_MAGIC, 8);
}

/* The block at the end of the state, or NULL. */
static const unsigned char *state_ext_find(const void *state, size_t size)
{
 const unsigned char *end;
 uint32_t stored_size, version;
 if (size < 16)
  return NULL;
 end = (const unsigned char*)state + size;
 if (memcmp(end - 8, STATE_EXT_MAGIC, 8))
  return NULL;
 stored_size = get32(end - 16);
 version = get32(end - 12);
 if (!((version == 1 && stored_size == EXT_V1_SIZE) ||
       (version == 2 && stored_size == EXT_V2_SIZE) ||
       (version == 3 && (stored_size == EXT_V3_SIZE || stored_size == EXT_RR5_V3_SIZE)) ||
       (version == 4 && stored_size == EXT_V4_SIZE) ||
       (version == 5 && stored_size == EXT_V5_SIZE) ||
       (version == STATE_EXT_VERSION && stored_size == EXT_SIZE)) ||
  size < stored_size)
  return NULL;
 return end - stored_size;
}

int state_ext_rr5_display_compatible(const void *state, size_t size)
{
 const unsigned char *p = state_ext_find(state, size);
 const unsigned char *end = (const unsigned char *)state + size;
 if (!p && size >= 8 && !memcmp(end - 8, STATE_EXT_MAGIC, 8)) return 0;
 if (p && get32(end - 12) >= 4)
  return !memcmp(p + EXT_DISPLAY, display_layout, sizeof(display_layout));
 if (p && get32(end - 12) == 3 && get32(end - 16) == EXT_RR5_V3_SIZE)
  return !memcmp(p + EXT_FAST_IO_STATE + 4, display_layout, sizeof(display_layout));
 return !display_layout[0] && !display_layout[1] && !display_layout[2];
}

size_t state_ext_strip(const void *state, size_t size)
{
 const unsigned char *p = state_ext_find(state, size);
 return p ? (size_t)(p - (const unsigned char*)state) : size;
}

/* Preflight only: never restore an allocation/patch mode from a state.
 * Older states were written with the original display configuration. */
int state_ext_display_compatible(const void *state, size_t size, int active_mode)
{
	const unsigned char *p = state_ext_find(state, size);
	uint32_t stored_mode = 0;
	/* A present but unsupported/corrupt extension is not a legacy state. */
	if (!p && size >= 8 && !memcmp((const unsigned char*)state + size - 8, STATE_EXT_MAGIC, 8))
		return 0;
	if (active_mode < LRPS2_PATCH_DISPLAY_OFF ||
  ((active_mode & ~(LRPS2_DISPLAY_STATE_CABLE | LRPS2_DISPLAY_STATE_CABLE720)) > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX) ||
  (active_mode && !(active_mode & 3)) ||
  ((active_mode & LRPS2_DISPLAY_STATE_CABLE720) && !(active_mode & LRPS2_DISPLAY_STATE_CABLE)))
		return 0;
	if (p && (get32((const unsigned char*)state + size - 12) >= 4 ||
  (get32((const unsigned char*)state + size - 12) == 3 &&
   get32((const unsigned char*)state + size - 16) == EXT_V3_SIZE)))
		stored_mode = get32(p + EXT_DISPLAY_MODE);
	return stored_mode == (uint32_t)active_mode;
}

void state_ext_read(const void *state, size_t size)
{
	const unsigned char *p = state_ext_find(state, size);
	const unsigned char *w;
	uint32_t audio;

	/* Old or extension-free states predate enlarged allocation attempts. */
	irxSetTTTFastIOState(0);
	if (!p)
	{
		mtgs_pending.pending  = 0;
		audio_queue_discard();
		ipu_decode.mba_count  = 0;
		ipu_decode.idec_ready = 1;
		ipu_decode.bdec_ready = 1;
		return;
	}
	if (get32((const unsigned char*)state + size - 12) >= 2)
		irxSetTTTFastIOState(get32(p + EXT_FAST_IO_STATE));
	w = p + EXT_WORDS;
	memcpy(mtgs_pending.regs, p + EXT_REGS, sizeof(mtgs_pending.regs));
	mtgs_pending.pending           = get32(w + 4 * EXT_W_PENDING) != 0;
	mtgs_pending.field             = get32(w + 4 * EXT_W_FIELD);
	mtgs_pending.registers_written = get32(w + 4 * EXT_W_REGS_WRITTEN);
	audio = get32(w + 4 * EXT_W_AUDIO_BYTES);
	if (audio > STATE_EXT_AUDIO)
		audio = STATE_EXT_AUDIO;
	mtgs_pending.audio_mark = audio_queue_load(p + EXT_AUDIO, audio,
			get32(w + 4 * EXT_W_AUDIO_MARK));
	ipu_decode.mba_count  = (int)get32(w + 4 * EXT_W_IPU_MBA);
	ipu_decode.idec_ready = get32(w + 4 * EXT_W_IPU_IDEC) != 0;
	ipu_decode.bdec_ready = get32(w + 4 * EXT_W_IPU_BDEC) != 0;
	/* (a state from before version 5 leaves the decoder as it is, as
	 * loading one always did) */
	if (get32((const unsigned char*)state + size - 12) >= 5)
		mdecStateLoad(p + EXT_MDEC);
	/* (and one from before version 6 the PS1 GPU's bridge) */
	if (get32((const unsigned char*)state + size - 12) >= 6)
		pgifStateLoad(p + EXT_PGIF);
}
