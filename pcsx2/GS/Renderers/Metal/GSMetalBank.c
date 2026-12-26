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

u8* gs_mtl_bank_open(bool two_colours, size_t* size)
{
	const u8* from           = (const u8*)(two_colours ? gs_mtl_bank_two_packed : gs_mtl_bank_packed);
	const size_t from_size   = two_colours ? GS_MTL_BANK_TWO_PACKED_BYTES : GS_MTL_BANK_PACKED_BYTES;
	const size_t bytes_size  = two_colours ? GS_MTL_BANK_TWO_BYTES : GS_MTL_BANK_BYTES;
	size_t wrote             = 0;
	u8* bytes                = (u8*)malloc(bytes_size);
	if (!bytes)
		return NULL;
	if (rzstd_decode(bytes, bytes_size, from, from_size, &wrote) != RZSTD_PROCESS_END
		|| wrote != bytes_size || memcmp(bytes, "MTLB", 4))
	{
		free(bytes);
		return NULL;
	}
	*size = bytes_size;
	return bytes;
}

void gs_mtl_bank_name(u32 function, char name[8])
{
	sprintf(name, "%c%u", function < GS_MTL_VS_COUNT ? 'v' : 'f', (unsigned)function);
}
