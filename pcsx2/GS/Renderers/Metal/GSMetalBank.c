/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#define GS_MTL_BANK_IOS
#endif
#endif

#include <encodings/rzstd.h>

#include "GSMetalBank.h"
#include "shaders/metal_bank.inc"

u8* gs_mtl_bank_open(size_t* size)
{
	size_t wrote = 0;
	u8* bytes    = (u8*)malloc(GS_MTL_BANK_BYTES);
	if (!bytes)
		return NULL;
	if (rzstd_decode(bytes, GS_MTL_BANK_BYTES, (const u8*)gs_mtl_bank_packed, GS_MTL_BANK_PACKED_BYTES, &wrote)
			!= RZSTD_PROCESS_END
		|| wrote != GS_MTL_BANK_BYTES || memcmp(bytes, "MTLB", 4))
	{
		free(bytes);
		return NULL;
	}
	*size = GS_MTL_BANK_BYTES;
	return bytes;
}

void gs_mtl_bank_name(u32 program, char name[8])
{
	sprintf(name, "%c%u", program < GS_MTL_VS_COUNT ? 'v' : 'f', (unsigned)program);
}
