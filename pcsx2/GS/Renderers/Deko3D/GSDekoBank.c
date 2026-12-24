/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>

#include "GSDekoBank.h"

/* The Switch 2 takes its own compiler's programs, and no others */
#ifdef __SWITCH2__
#include "shaders/drako3d_bank.inc"
#else
#include "shaders/deko3d_bank.inc"
#endif

static u32 bank_word(const gs_dk_bank* b, u32 i)
{
	u32 v;
	memcpy(&v, b->bytes + i * 4, 4);
	return v;
}

bool gs_dk_bank_open(gs_dk_bank* b)
{
	size_t wrote = 0;
	memset(b, 0, sizeof(*b));
	b->bytes = (u8*)malloc(GS_DK_BANK_BYTES);
	if (!b->bytes)
		return false;
	if (rzstd_decode(b->bytes, GS_DK_BANK_BYTES, (const u8*)gs_dk_bank_packed, GS_DK_BANK_PACKED_BYTES, &wrote)
			!= RZSTD_PROCESS_END
		|| wrote != GS_DK_BANK_BYTES || bank_word(b, 0) != GS_DK_BANK_MAGIC || bank_word(b, 1) != GS_DK_PROGRAMS)
	{
		gs_dk_bank_close(b);
		return false;
	}
	b->code         = b->bytes + bank_word(b, 2);
	b->code_size    = bank_word(b, 3);
	b->scratch_size = bank_word(b, 4);
	return true;
}

void gs_dk_bank_close(gs_dk_bank* b)
{
	free(b->bytes);
	memset(b, 0, sizeof(*b));
}

const void* gs_dk_bank_control(const gs_dk_bank* b, u32 program)
{
	return b->bytes + bank_word(b, GS_DK_BANK_HEADER_WORDS + program * 2);
}

u32 gs_dk_bank_code_offset(const gs_dk_bank* b, u32 program)
{
	return bank_word(b, GS_DK_BANK_HEADER_WORDS + program * 2 + 1);
}
